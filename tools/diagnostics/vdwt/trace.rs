// Included in vdwt's quant module for a single-thread offline replay.
fn trace_row(q: &Quantizer, src: &[i16], dst: &mut [i32]) -> (u32, u64) {
    use std::io::{Read, Write};
    use std::fs::File;
    use std::sync::{LazyLock, Mutex};
    static STREAM: LazyLock<Mutex<(File, bool)>> = LazyLock::new(|| {
        let replay = std::env::var_os("VDWT_REPLAY").is_some();
        let file = if replay { File::open("levels.bin") } else { File::create("rows.bin") };
        Mutex::new((file.unwrap(), replay))
    });
    let mut stream = STREAM.lock().unwrap();
    let (mut nz, mut bits) = (0, 0);
    for (input, output) in src.chunks(128).zip(dst.chunks_mut(128)) {
        if stream.1 {
            let mut buf = [0u8; 516];
            stream.0.read_exact(&mut buf).unwrap();
            for (v, bytes) in output.iter_mut().zip(buf.chunks_exact(4)) {
                *v = i32::from_le_bytes(bytes.try_into().unwrap());
            }
            let stats = u32::from_le_bytes(buf[512..].try_into().unwrap());
            let mut expected = [0; 128];
            let (n, b) = q.quantize_row_stats_any(input, &mut expected);
            assert_eq!(&expected[..output.len()], output);
            assert_eq!(stats, n + ((b as u32) << 16));
            nz += stats & 65535;
            bits += u64::from(stats >> 16);
        } else {
            let mut buf = [0u8; 264];
            buf[..4].copy_from_slice(&q.inv_q16.to_le_bytes());
            buf[4..8].copy_from_slice(&q.bias_q16.to_le_bytes());
            for (v, bytes) in input.iter().zip(buf[8..].chunks_exact_mut(2)) {
                bytes.copy_from_slice(&v.to_le_bytes());
            }
            stream.0.write_all(&buf).unwrap();
            let (n, b) = q.quantize_row_stats_any(input, output);
            nz += n;
            bits += b;
        }
    }
    (nz, bits)
}
