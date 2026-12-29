// Private probe ABI. The C++ caller owns each handle exclusively, serializes
// calls and supplies fresh connection identities. No ROS objects cross it.
extern crate iceoryx2_bb_loggers;
use iceoryx2_cal::{
    shm_allocator::PointerOffset,
    static_storage::file::NamedConceptBuilder,
    zero_copy_connection::{recommended::Ipc, *},
};

const CHANNEL: ChannelId = ChannelId::new(0);
const STRIDE: usize = 16;
const COUNT: usize = 4;
type Tx = <Ipc as ZeroCopyConnection>::Sender;
type Rx = <Ipc as ZeroCopyConnection>::Receiver;

enum Port {
    Writer(Tx, FileName),
    Reader(Rx),
    Retired,
}
pub struct Handle {
    port: Port,
    // Writer tracks in-flight slots. Reader tracks loans taken and still held.
    slots: i32,
    count: usize,
}

fn bit(p: PointerOffset) -> i32 {
    1 << (p.offset() / STRIDE)
}

#[no_mangle]
pub extern "C" fn probe_open(id: u64, writer: bool) -> *mut Handle {
    probe_open_sized(id, writer, COUNT, 1)
}

// Test-only sizes. Keep the sign bit free for errors in the mask ABI.
#[no_mangle]
pub extern "C" fn probe_open_sized(
    id: u64,
    writer: bool,
    count: usize,
    depth: usize,
) -> *mut Handle {
    if count == 0 || count > 31 || depth == 0 || depth > count {
        return std::ptr::null_mut();
    }
    let name = FileName::new(format!("experiment_{id}").as_bytes()).unwrap();
    let builder = <Ipc as ZeroCopyConnection>::Builder::new(&name)
        .buffer_size(depth)
        .enable_safe_overflow(true)
        .receiver_max_borrowed_chunks_per_channel(2)
        .max_supported_shared_memory_segments(1)
        .number_of_channels(1)
        .number_of_chunks_per_segment(count);
    let port = if writer {
        builder.create_sender().map(|tx| Port::Writer(tx, name))
    } else {
        builder.create_receiver().map(Port::Reader)
    };
    match port {
        Ok(port) => Box::into_raw(Box::new(Handle {
            port,
            slots: 0,
            count,
        })),
        Err(e) => {
            eprintln!("{e}");
            std::ptr::null_mut()
        }
    }
}

// Returns a bit mask of evicted or received slots, zero for none, -1 on error.
#[no_mangle]
pub extern "C" fn probe_send(h: &mut Handle, slot: usize) -> i32 {
    let Port::Writer(tx, _) = &h.port else {
        return -1;
    };
    if slot >= h.count || h.slots & (1 << slot) != 0 {
        return -1;
    }
    let Ok(old) = tx.try_send(PointerOffset::new(slot * STRIDE), STRIDE, CHANNEL) else {
        return -1;
    };
    let displaced = old.map_or(0, bit);
    h.slots = (h.slots | (1 << slot)) & !displaced;
    displaced
}

#[no_mangle]
pub extern "C" fn probe_take(h: &mut Handle) -> i32 {
    let Port::Reader(rx) = &h.port else { return -1 };
    let Ok(next) = rx.receive(CHANNEL) else {
        return -1;
    };
    let taken = next.map_or(0, bit);
    h.slots |= taken;
    taken
}

#[no_mangle]
pub extern "C" fn probe_release(h: &mut Handle, slot: usize) -> i32 {
    let Port::Reader(rx) = &h.port else { return -1 };
    if slot >= h.count || h.slots & (1 << slot) == 0 {
        return -1;
    }
    if rx
        .release(PointerOffset::new(slot * STRIDE), CHANNEL)
        .is_err()
    {
        return -1;
    }
    h.slots &= !(1 << slot);
    0
}

#[no_mangle]
pub extern "C" fn probe_collect(h: &mut Handle) -> i32 {
    let Port::Writer(tx, _) = &h.port else {
        return -1;
    };
    let mut mask = 0;
    if tx
        .reclaim(CHANNEL, |p| {
            assert_eq!(mask & bit(p), 0);
            mask |= bit(p)
        })
        .is_err()
    {
        return -1;
    }
    assert_eq!(mask & h.slots, mask);
    h.slots &= !mask;
    mask
}

/// # Safety
/// Caller has confirmed exit of the sole receiver and excludes any reconnect under this name.
#[no_mangle]
pub unsafe extern "C" fn probe_reap(h: &mut Handle) -> i32 {
    if !matches!(h.port, Port::Writer(..)) {
        return -1;
    }
    let Port::Writer(tx, name) = std::mem::replace(&mut h.port, Port::Retired) else {
        unreachable!()
    };
    // Retiring the handle blocks all future submissions, including on failure.
    if unsafe { Ipc::remove_receiver(&name, &Default::default()) }.is_err() {
        return -1;
    }
    let mut mask = 0;
    unsafe {
        tx.acquire_used_offsets(|p| {
            assert_eq!(mask & bit(p), 0);
            mask |= bit(p)
        })
    };
    assert_eq!(mask, h.slots);
    h.slots = 0;
    mask
}

/// # Safety
/// Exactly one close per successful open, after all outstanding references end.
#[no_mangle]
pub unsafe extern "C" fn probe_close(h: *mut Handle) {
    let h = unsafe { Box::from_raw(h) };
    assert_eq!(h.slots, 0);
}

/// # Safety
/// Caller has confirmed the sole sender exited and excludes reconnect under this name.
/// The surviving reader still owns its mapping and may return the held slot.
#[no_mangle]
pub unsafe extern "C" fn probe_writer_died(h: &mut Handle) -> i32 {
    use iceoryx2_cal::static_storage::file::NamedConcept;
    let Port::Reader(rx) = &h.port else { return -1 };
    if unsafe { Ipc::remove_sender(rx.name(), &Default::default()) }.is_err() {
        return -1;
    }
    0
}
