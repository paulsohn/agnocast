// SPDX-License-Identifier: GPL-2.0-only OR BSD-2-Clause
#include "agnocast_internal.h"
#include <linux/file.h>

int major;
struct class * agnocast_class;
struct device * agnocast_device;

DECLARE_RWSEM(global_htables_rwsem);

DEFINE_HASHTABLE(proc_info_htable, PROC_INFO_HASH_BITS);
LIST_HEAD(pending_pools);
unsigned int pool_records;

void retire_pool(struct process_info * entry)
{
  if (entry->pool_file) fput(entry->pool_file);
  if (!entry->unnamed && entry->role != PROCESS_ROLE_UNLINK_DAEMON) --pool_records;
#ifndef KUNIT_BUILD
  if (!entry->unnamed) mntput(entry->ipc_mount);
#endif
  kfree_rcu(entry, rcu_head);
}

DEFINE_HASHTABLE(discovery_agent_htable, DISCOVERY_AGENT_HASH_BITS);
DEFINE_HASHTABLE(topic_hashtable, TOPIC_HASH_BITS);
DEFINE_HASHTABLE(bridge_htable, TOPIC_HASH_BITS);
DEFINE_HASHTABLE(domain_rule_htable, TOPIC_HASH_BITS);

DEFINE_SPINLOCK(pid_queue_lock);
pid_t exit_pid_queue[EXIT_QUEUE_SIZE];
uint32_t queue_head;
uint32_t queue_tail;

struct task_struct * worker_task;
DECLARE_WAIT_QUEUE_HEAD(worker_wait);
int has_new_pid;
bool rescan_exits;

struct tracepoint * tp_sched_process_exit;

static void pre_handler_subscriber_exit(struct topic_wrapper * wrapper, const pid_t pid)
{
  // Unlinked as a batch so the notify lists are rebuilt once instead of once per subscriber, which
  // would repeat the same work and land on the same result.
  HLIST_HEAD(leaving);
  struct subscriber_info * sub_info;
  int bkt_sub_info;
  struct hlist_node * tmp_sub_info;
  hash_for_each_safe(wrapper->topic->sub_info_htable, bkt_sub_info, tmp_sub_info, sub_info, node)
  {
    if (sub_info->pid != pid) continue;

    hash_del(&sub_info->node);
    hlist_add_head(&sub_info->node, &leaving);
  }

  if (hlist_empty(&leaving)) return;

  // Before the frees below, so that no list is left pointing at a released context.
  agnocast_rebuild_notify_lists(wrapper);

  struct hlist_node * tmp_leaving;
  hlist_for_each_entry_safe(sub_info, tmp_leaving, &leaving, node)
  {
    const unsigned int slot = sub_info->reference_slot;
    __clear_bit(slot, wrapper->topic->subscriber_slots);

    hlist_del(&sub_info->node);
    free_subscriber_info(sub_info);

    struct rb_root * root = &wrapper->topic->entries;
    struct rb_node * node = rb_first(root);
    while (node) {
      struct entry_node * en = rb_entry(node, struct entry_node, node);
      node = rb_next(node);

      // The subscriber may not have referenced this entry, so the bit may already be 0.
      clear_bit(slot, en->referencing_subscribers);

      if (agnocast_is_referenced(en)) continue;

      bool publisher_exited = false;
      struct publisher_info * pub_info;
      uint32_t hash_val = hash_min(en->publisher_id, PUB_INFO_HASH_BITS);
      hash_for_each_possible(wrapper->topic->pub_info_htable, pub_info, node, hash_val)
      {
        if (pub_info->id == en->publisher_id) {
          const struct process_info * pub_proc_info = agnocast_find_process_info(pub_info->pid);
          if (!pub_proc_info) {
            publisher_exited = true;
          }
          break;
        }
      }
      if (!publisher_exited) continue;

      agnocast_remove_entry_node(wrapper, en);

      pub_info->entries_num--;
      if (pub_info->entries_num == 0) {
        hash_del(&pub_info->node);
        free_publisher_info(pub_info);
      }
    }
  }
}

static void pre_handler_publisher_exit(struct topic_wrapper * wrapper, const pid_t pid)
{
  struct publisher_info * pub_info;
  int bkt_pub_info;
  struct hlist_node * tmp_pub_info;
  hash_for_each_safe(wrapper->topic->pub_info_htable, bkt_pub_info, tmp_pub_info, pub_info, node)
  {
    if (pub_info->pid != pid) continue;

    const topic_local_id_t publisher_id = pub_info->id;
    // No owner can retry after exit. Permit the pressure sweep to retire this
    // record once the last outstanding subscriber reference has gone.
    pub_info->removed = true;
    pub_info->awaiting_owner = false;
    // A retained entry must never acquire a new owner when this PID recycles.
    pub_info->pid = -1;

    // Publisher-side handles do not participate in reference counting, so we don't need
    // to remove publisher references. Just clean up entries that have no subscriber references.
    struct rb_root * root = &wrapper->topic->entries;
    struct rb_node * node = rb_first(root);
    while (node) {
      struct entry_node * en = rb_entry(node, struct entry_node, node);
      node = rb_next(node);

      if (en->publisher_id != publisher_id) continue;

      if (!agnocast_is_referenced(en)) {
        pub_info->entries_num--;
        agnocast_remove_entry_node(wrapper, en);
      }
    }

    if (pub_info->entries_num == 0) {
      hash_del(&pub_info->node);
      free_publisher_info(pub_info);
    }
  }
}

int agnocast_get_size_sub_info_htable(struct topic_wrapper * wrapper)
{
  int count = 0;
  struct subscriber_info * sub_info;
  int bkt_sub_info;
  hash_for_each(wrapper->topic->sub_info_htable, bkt_sub_info, sub_info, node)
  {
    count++;
  }
  return count;
}

int agnocast_get_size_pub_info_htable(struct topic_wrapper * wrapper)
{
  int count = 0;
  struct publisher_info * pub_info;
  int bkt_pub_info;
  hash_for_each(wrapper->topic->pub_info_htable, bkt_pub_info, pub_info, node)
  {
    count++;
  }
  return count;
}

bool agnocast_wrapper_has_domain_endpoints(const struct topic_wrapper * wrapper)
{
  struct publisher_info * pub_info;
  struct subscriber_info * sub_info;
  int bkt;
  hash_for_each(wrapper->topic->pub_info_htable, bkt, pub_info, node)
  {
    if (pub_info->domain_id == wrapper->domain_id) return true;
  }
  hash_for_each(wrapper->topic->sub_info_htable, bkt, sub_info, node)
  {
    if (sub_info->domain_id == wrapper->domain_id) return true;
  }
  return false;
}

void agnocast_release_topic_wrapper(struct topic_wrapper * wrapper)
{
  hash_del(&wrapper->node);
  kfree(wrapper->key);

  // Grouped domains share one topic_struct, so it (and everything it owns) is
  // torn down only when the last referencing wrapper is released. This is the
  // single place that frees the shared rbtree and pub/sub tables.
  if (--wrapper->topic->wrapper_refcnt == 0) {
    struct rb_node * node = rb_first(&wrapper->topic->entries);
    while (node) {
      struct entry_node * en = rb_entry(node, struct entry_node, node);
      node = rb_next(node);
      rb_erase(&en->node, &wrapper->topic->entries);
      kfree(en);
    }

    struct publisher_info * pub_info;
    int bkt_pub;
    struct hlist_node * tmp_pub;
    hash_for_each_safe(wrapper->topic->pub_info_htable, bkt_pub, tmp_pub, pub_info, node)
    {
      hash_del(&pub_info->node);
      free_publisher_info(pub_info);
    }

    struct subscriber_info * sub_info;
    int bkt_sub;
    struct hlist_node * tmp_sub;
    hash_for_each_safe(wrapper->topic->sub_info_htable, bkt_sub, tmp_sub, sub_info, node)
    {
      hash_del(&sub_info->node);
      free_subscriber_info(sub_info);
    }

    kfree(wrapper->topic);
  }
  kfree(wrapper);
}

bool agnocast_is_referenced(struct entry_node * en)
{
  return !bitmap_empty(en->referencing_subscribers, MAX_TOPIC_LOCAL_ID);
}

struct process_info * agnocast_find_process_info(const pid_t pid)
{
  struct process_info * proc_info;
  uint32_t hash_val = hash_min(pid, PROC_INFO_HASH_BITS);
  hash_for_each_possible(proc_info_htable, proc_info, node, hash_val)
  {
    if (proc_info->global_pid == pid) {
      return proc_info;
    }
  }

  return NULL;
}

void agnocast_remove_entry_node(struct topic_wrapper * wrapper, struct entry_node * en)
{
  rb_erase(&en->node, &wrapper->topic->entries);
  kfree(en);
}

void agnocast_process_exit(void * data, struct task_struct * task)
{
  // Wait until all threads in the thread group have exited.
  // The thread group leader isn't always the last to exit, so instead of checking
  // pid == tgid, we check that no live threads remain in the group.
  if (atomic_read(&task->signal->live) != 0) return;

  // Skip non-Agnocast PIDs to avoid the full
  // enqueue → wake → dequeue → rwsem pipeline for unrelated exits.
  agnocast_enqueue_exit_pid(task->tgid);
}

void agnocast_enqueue_exit_pid(const pid_t pid)
{
  unsigned long flags;
  uint32_t next;

  // The tracepoint runs before PID reuse. Mark the registration itself,
  // once, even if multiple threads observe the last live count.
  if (!agnocast_mark_exiting(pid)) return;

  spin_lock_irqsave(&pid_queue_lock, flags);

  next = (queue_tail + 1) & EXIT_QUEUE_MASK;

  if (next != queue_head) {  // queue is not full
    exit_pid_queue[queue_tail] = pid;
    queue_tail = next;
  } else {
    // The ring is a wakeup optimization. The marked records remain authoritative.
    rescan_exits = true;
  }
  smp_store_release(&has_new_pid, 1);
  spin_unlock_irqrestore(&pid_queue_lock, flags);
  wake_up_interruptible(&worker_wait);
}

// Caller holds global_htables_rwsem (write).
void agnocast_remove_discovery_agent_by_pid(const pid_t pid)
{
  struct discovery_agent_info * agent;
  struct hlist_node * tmp;
  hash_for_each_possible_safe(
    discovery_agent_htable, agent, tmp, node, hash_min(pid, DISCOVERY_AGENT_HASH_BITS))
  {
    if (agent->pid == pid) {
      hash_del_rcu(&agent->node);
      kfree_rcu(agent, rcu_head);
      return;
    }
  }
}

// With mark set, report only a new transition to exiting. Otherwise check membership.
static bool lookup_registration(pid_t pid, bool mark)
{
  struct process_info * proc_info;
  struct discovery_agent_info * agent;
  bool found = false;
  rcu_read_lock();
  hash_for_each_possible_rcu(proc_info_htable, proc_info, node, hash_min(pid, PROC_INFO_HASH_BITS))
  {
    if (proc_info->global_pid == pid) {
      found = !mark || !atomic_xchg(&proc_info->exiting, 1);
      break;
    }
  }
  if (!found || mark) {
    hash_for_each_possible_rcu(
      discovery_agent_htable, agent, node, hash_min(pid, DISCOVERY_AGENT_HASH_BITS))
    {
      if (agent->pid == pid) {
        found |= !mark || !atomic_xchg(&agent->exiting, 1);
      }
    }
  }
  rcu_read_unlock();
  return found;
}

bool is_agnocast_pid(const pid_t pid)
{
  return lookup_registration(pid, false);
}

bool agnocast_mark_exiting(pid_t pid)
{
  return lookup_registration(pid, true);
}

#ifdef KUNIT_BUILD
void agnocast_process_exit_cleanup(const pid_t pid)
{
  agnocast_mark_exiting(pid);
  agnocast_drain_marked(pid);
}
#endif

void agnocast_drain_marked(pid_t pid)
{
  down_write(&global_htables_rwsem);
  agnocast_drain_marked_locked(pid);
  up_write(&global_htables_rwsem);
}

// Also called before registration. A delayed or duplicate notification
// cannot match an unmarked replacement that happens to have the same PID.
void agnocast_drain_marked_locked(pid_t pid)
{
  struct discovery_agent_info * agent;
  struct hlist_node * tmp;
  hash_for_each_possible_safe(
    discovery_agent_htable, agent, tmp, node, hash_min(pid, DISCOVERY_AGENT_HASH_BITS))
  {
    if (agent->pid == pid && atomic_read(&agent->exiting)) {
      hash_del_rcu(&agent->node);
      kfree_rcu(agent, rcu_head);
    }
  }
  struct process_info * proc_info = agnocast_find_process_info(pid);
  if (!proc_info || !atomic_read(&proc_info->exiting)) return;

  hash_del_rcu(&proc_info->node);
  if (proc_info->unnamed || proc_info->role == PROCESS_ROLE_UNLINK_DAEMON) {
    retire_pool(proc_info);
  } else {
    list_add_tail(&proc_info->pending, &pending_pools);
  }

  free_memory(pid);

  struct topic_wrapper * wrapper;
  struct hlist_node * node;
  int bkt;
  hash_for_each_safe(topic_hashtable, bkt, node, wrapper, node)
  {
    pre_handler_publisher_exit(wrapper, pid);

    pre_handler_subscriber_exit(wrapper, pid);

    // Release this wrapper once its own domain has no endpoints left.
    if (!agnocast_wrapper_has_domain_endpoints(wrapper)) {
      agnocast_release_topic_wrapper(wrapper);
    }
  }

  struct bridge_info * br_info;
  hash_for_each_safe(bridge_htable, bkt, tmp, br_info, node)
  {
    if (br_info->pid == pid) {
      hash_del(&br_info->node);
      kfree(br_info->topic_name);
      kfree(br_info);
    }
  }

#ifndef KUNIT_BUILD
  dev_info(agnocast_device, "Process (pid=%d) has exited. (%s)\n", pid, __func__);
#endif
}

void agnocast_rescan_exits(void)
{
  int bkt;
  struct hlist_node * next;
  struct process_info * proc;
  struct discovery_agent_info * agent;
  down_write(&global_htables_rwsem);
  hash_for_each_safe(proc_info_htable, bkt, next, proc, node) {
    if (atomic_read(&proc->exiting)) agnocast_drain_marked_locked(proc->global_pid);
  }
  hash_for_each_safe(discovery_agent_htable, bkt, next, agent, node) {
    if (atomic_read(&agent->exiting)) {
      hash_del_rcu(&agent->node);
      kfree_rcu(agent, rcu_head);
    }
  }
  up_write(&global_htables_rwsem);
}
