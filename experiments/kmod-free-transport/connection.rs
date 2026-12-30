// Private probe ABI. The C++ caller owns each handle exclusively, serializes
// calls and supplies fresh connection identities. No ROS objects cross it.
extern crate iceoryx2_bb_loggers;
use iceoryx2_cal::{
    shm_allocator::{PointerOffset, SegmentId},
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
    slots: Vec<bool>,
    released: Vec<usize>,
    count: usize,
    width: usize,
}

// The fixture mask flattens (segment, offset) only at the C++ boundary.
fn index(p: PointerOffset, width: usize) -> usize {
    assert!(p.offset() % STRIDE == 0 && p.offset() / STRIDE < width);
    p.segment_id().value() as usize * width + p.offset() / STRIDE
}

fn pointer(slot: usize, width: usize) -> PointerOffset {
    PointerOffset::from_offset_and_segment_id(
        (slot % width) * STRIDE,
        SegmentId::new((slot / width) as u8),
    )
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
    probe_open_segments(id, writer, count, depth, 1)
}

#[no_mangle]
pub extern "C" fn probe_open_segments(
    id: u64,
    writer: bool,
    width: usize,
    depth: usize,
    segments: u8,
) -> *mut Handle {
    let count = width.saturating_mul(segments as usize);
    if count == 0 || count > 31 || depth == 0 || depth > count {
        return std::ptr::null_mut();
    }
    open(id, writer, width, depth, segments, 2)
}

#[no_mangle]
pub extern "C" fn stream_open(
    id: u64,
    writer: bool,
    count: usize,
    depth: usize,
    credits: usize,
) -> *mut Handle {
    open(id, writer, count, depth, 1, credits)
}

fn open(
    id: u64,
    writer: bool,
    width: usize,
    depth: usize,
    segments: u8,
    credits: usize,
) -> *mut Handle {
    let count = width * segments as usize;
    let name = FileName::new(format!("experiment_{id}").as_bytes()).unwrap();
    let builder = <Ipc as ZeroCopyConnection>::Builder::new(&name)
        .buffer_size(depth)
        .enable_safe_overflow(true)
        .receiver_max_borrowed_chunks_per_channel(credits)
        .max_supported_shared_memory_segments(segments)
        .number_of_channels(1)
        .number_of_chunks_per_segment(width);
    let port = if writer {
        builder.create_sender().map(|tx| Port::Writer(tx, name))
    } else {
        builder.create_receiver().map(Port::Reader)
    };
    match port {
        Ok(port) => Box::into_raw(Box::new(Handle {
            port,
            slots: vec![false; count],
            released: Vec::with_capacity(count),
            count,
            width,
        })),
        Err(e) => {
            eprintln!("{e}");
            std::ptr::null_mut()
        }
    }
}

// Returns the one-based index of an evicted or received slot, zero for none, -1 on error.
#[no_mangle]
pub extern "C" fn stream_send(h: &mut Handle, slot: usize) -> i32 {
    let Port::Writer(tx, _) = &h.port else {
        return -1;
    };
    if slot >= h.count || h.slots[slot] {
        return -1;
    }
    let Ok(old) = tx.try_send(pointer(slot, h.width), STRIDE, CHANNEL) else {
        return -1;
    };
    h.slots[slot] = true;
    old.map_or(0, |p| {
        let i = index(p, h.width);
        assert!(std::mem::take(&mut h.slots[i]));
        (i + 1) as i32
    })
}

#[no_mangle]
pub extern "C" fn stream_take(h: &mut Handle) -> i32 {
    let Port::Reader(rx) = &h.port else { return -1 };
    let Ok(next) = rx.receive(CHANNEL) else {
        return -1;
    };
    next.map_or(0, |p| {
        let i = index(p, h.width);
        assert!(!std::mem::replace(&mut h.slots[i], true));
        (i + 1) as i32
    })
}

// Preserve the small-mask ABI for the bounded protocol fixtures.
fn mask(code: i32) -> i32 {
    if code <= 0 {
        code
    } else {
        1 << (code - 1)
    }
}
#[no_mangle]
pub extern "C" fn probe_send(h: &mut Handle, slot: usize) -> i32 {
    mask(stream_send(h, slot))
}
#[no_mangle]
pub extern "C" fn probe_take(h: &mut Handle) -> i32 {
    mask(stream_take(h))
}

#[no_mangle]
pub extern "C" fn probe_release(h: &mut Handle, slot: usize) -> i32 {
    match probe_try_release(h, slot) {
        0 => 0,
        _ => -1,
    }
}

// Full leaves the borrow live. A caller can retry only that result.
#[no_mangle]
pub extern "C" fn probe_try_release(h: &mut Handle, slot: usize) -> i32 {
    let Port::Reader(rx) = &h.port else { return -1 };
    if slot >= h.count || !h.slots[slot] {
        return -1;
    }
    match rx.release(pointer(slot, h.width), CHANNEL) {
        Ok(()) => (),
        Err(ZeroCopyReleaseError::RetrieveBufferFull) => return 1,
    }
    h.slots[slot] = false;
    0
}

#[no_mangle]
pub extern "C" fn stream_collect(h: &mut Handle) -> i32 {
    let Port::Writer(tx, _) = &h.port else {
        return -1;
    };
    assert!(h.released.is_empty());
    if tx
        .reclaim(CHANNEL, |p| {
            let i = index(p, h.width);
            assert!(std::mem::take(&mut h.slots[i]));
            h.released.push(i);
        })
        .is_err()
    {
        return -1;
    }
    h.released.len() as i32
}

/// # Safety
/// Caller has confirmed exit of the sole receiver and excludes any reconnect under this name.
#[no_mangle]
pub unsafe extern "C" fn stream_reap(h: &mut Handle) -> i32 {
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
    assert!(h.released.is_empty());
    unsafe {
        tx.acquire_used_offsets(|p| {
            let i = index(p, h.width);
            assert!(std::mem::take(&mut h.slots[i]));
            h.released.push(i);
        })
    };
    assert!(!h.slots.contains(&true));
    h.released.len() as i32
}

#[no_mangle]
pub extern "C" fn stream_pop(h: &mut Handle) -> usize {
    h.released.pop().unwrap()
}

fn released_mask(h: &mut Handle) -> i32 {
    h.released.drain(..).fold(0, |m, i| m | (1 << i))
}
#[no_mangle]
pub extern "C" fn probe_collect(h: &mut Handle) -> i32 {
    if stream_collect(h) < 0 {
        -1
    } else {
        released_mask(h)
    }
}
/// # Safety
/// Same peer exit precondition as stream_reap.
#[no_mangle]
pub unsafe extern "C" fn probe_reap(h: &mut Handle) -> i32 {
    if unsafe { stream_reap(h) } < 0 {
        -1
    } else {
        released_mask(h)
    }
}

/// # Safety
/// Exactly one close per successful open, after all outstanding references end.
#[no_mangle]
pub unsafe extern "C" fn probe_close(h: *mut Handle) {
    let h = unsafe { Box::from_raw(h) };
    assert!(!h.slots.contains(&true) && h.released.is_empty());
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

/// # Safety
/// The sole writer has exited, this identity cannot reconnect and every
/// remaining borrow was relinquished by the application into the retry FIFO.
/// There is no sender to collect these offsets. Retire the entire connection.
#[no_mangle]
pub unsafe extern "C" fn probe_retire_orphan(h: &mut Handle, pending: i32) -> i32 {
    let Port::Reader(rx) = &h.port else { return -1 };
    if h.slots
        .iter()
        .enumerate()
        .any(|(i, &active)| active != (pending != 0 && pending & (1 << i) != 0))
        || rx.has_data(CHANNEL)
    {
        return -1;
    }
    if unsafe { probe_writer_died(h) } != 0 {
        return -1;
    }
    h.port = Port::Retired;
    h.slots.fill(false);
    0
}

/// Snapshot after consuming a coalesced event. New publishes also signal
/// the connection, so a negative result cannot lose a later notification.
#[no_mangle]
pub extern "C" fn stream_ready(h: &Handle) -> bool {
    let Port::Reader(rx) = &h.port else {
        unreachable!()
    };
    rx.has_data(CHANNEL)
}

/// The fixed-size transport drains completions at the next publish or
/// retirement. A dependency update must preserve room for every slot.
#[test]
fn every_slot_can_return_before_reclaim() {
    for depth in [1, 8, 5000, 65536] {
        let credits = depth + 2;
        let count = depth + credits + 1;
        let id = (u64::from(std::process::id()) << 32) | depth as u64;
        let writer = stream_open(id, true, count, depth, credits);
        let reader = stream_open(id, false, count, depth, credits);
        assert!(!writer.is_null() && !reader.is_null());
        // SAFETY: these are distinct, exclusively owned test handles.
        // No outstanding descriptors remain when closing either handle.
        unsafe {
            for slot in 0..count {
                assert_eq!(stream_send(&mut *writer, slot), 0);
                assert_eq!(stream_take(&mut *reader), (slot + 1) as i32);
                assert_eq!(probe_try_release(&mut *reader, slot), 0);
            }
            assert_eq!(stream_collect(&mut *writer), count as i32);
            for slot in (0..count).rev() {
                assert_eq!(stream_pop(&mut *writer), slot);
            }
            assert_eq!(stream_collect(&mut *writer), 0);
            probe_close(reader);
            probe_close(writer);
        }
    }
}
