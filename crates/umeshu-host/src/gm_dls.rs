//! Minimal DLS Level 1 collection with a single looped mono PCM instrument.

fn chunk(id: &[u8; 4], data: &[u8]) -> Vec<u8> {
    let mut out = id.to_vec();
    out.extend_from_slice(&(data.len() as u32).to_le_bytes());
    out.extend_from_slice(data);
    out.resize(out.len().next_multiple_of(2), 0);
    out
}

fn container(id: &[u8; 4], form: &[u8; 4], children: &[Vec<u8>]) -> Vec<u8> {
    let mut data = form.to_vec();
    for child in children {
        data.extend_from_slice(child);
    }
    chunk(id, &data)
}

fn list(form: &[u8; 4], children: &[Vec<u8>]) -> Vec<u8> {
    container(b"LIST", form, children)
}

/// Generate the fallback collection in Windows RIFF byte order.
pub(crate) fn collection() -> Vec<u8> {
    // GUID_DefaultGMCollection = {F17E8673-C3B4-11D1-870B-00600893B1BD} (upstream/wine/include/dmusici.h)
    let guid = [
        0x73, 0x86, 0x7e, 0xf1, 0xb4, 0xc3, 0xd1, 0x11, 0x87, 0x0b, 0x00, 0x60, 0x08, 0x93, 0xb1,
        0xbd,
    ];
    // Bank zero, program zero, one region spanning all keys and velocities.
    let instrument_header = [1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    let region_header = [0, 0, 127, 0, 0, 0, 127, 0, 0, 0, 0, 0];
    let wave_link = [0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0];
    let mut sample_params = [0u8; 36];
    sample_params[0] = 20; // WSMPL header length
    sample_params[4] = 69; // A4
    sample_params[16] = 1; // one forward loop
    sample_params[20] = 16; // WLOOP length
    sample_params[32] = 32; // sample frames in the loop
    let region = list(
        b"rgn ",
        &[
            chunk(b"rgnh", &region_header),
            chunk(b"wsmp", &sample_params),
            chunk(b"wlnk", &wave_link),
        ],
    );
    let instrument = list(
        b"ins ",
        &[
            chunk(b"insh", &instrument_header),
            list(b"lrgn", &[region]),
            list(b"lart", &[chunk(b"art1", &[8, 0, 0, 0, 0, 0, 0, 0])]),
        ],
    );

    let mut fmt = Vec::from([1, 0, 1, 0]); // PCM, mono
    fmt.extend_from_slice(&14080u32.to_le_bytes());
    fmt.extend_from_slice(&28160u32.to_le_bytes());
    fmt.extend_from_slice(&[2, 0, 16, 0]); // block alignment, bits per sample
    let samples: Vec<u8> = (0..32i16)
        .flat_map(|i| ((8 - (i - 16).abs()) * 512).to_le_bytes())
        .collect();
    let wave = list(b"wave", &[chunk(b"fmt ", &fmt), chunk(b"data", &samples)]);
    container(
        b"RIFF",
        b"DLS ",
        &[
            chunk(b"dlid", &guid),
            chunk(b"colh", &1u32.to_le_bytes()),
            list(b"lins", &[instrument]),
            chunk(b"ptbl", &[8, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0]),
            list(b"wvpl", &[wave]),
        ],
    )
}
