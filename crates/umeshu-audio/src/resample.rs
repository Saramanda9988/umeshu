//! Zero-allocation 8-tap Lanczos-4 polyphase resampler for DirectSound buffers.
//!
//! Uses a `const` 65x8 polyphase table (2,080 bytes, L1-cache resident) with
//! unity DC gain on every phase row and exact integer sample-position tracking
//! (`i64` / `u64` / `i128`) so there is zero floating-point phase drift over
//! arbitrarily long buffers.

use crate::{MixParams, decode_frame};

/// Number of sub-phase intervals in [`LANCZOS4_TABLE`].
const POLYPHASE_PHASES: usize = 64;

/// Number of filter taps per phase (Lanczos-4 support `[-4, 4]`).
const POLYPHASE_TAPS: usize = 8;

/// Precomputed 65-phase x 8-tap Lanczos-4 kernel normalized to exact unity DC gain.
///
/// Row `p` corresponds to fractional offset `alpha = p / 64.0`, with tap `k`
/// sampling `ipos + k - 3` (distance `(k - 3) - alpha`). Including phase `64`
/// allows branchless linear interpolation between `LANCZOS4_TABLE[p]` and
/// `LANCZOS4_TABLE[p + 1]` for any `p in 0..64`.
#[allow(clippy::excessive_precision)]
const LANCZOS4_TABLE: [[f32; POLYPHASE_TAPS]; POLYPHASE_PHASES + 1] = [
    [ 0.0_f32,  0.0_f32,  0.0_f32,  1.00000000e+00_f32,  0.0_f32,  0.0_f32,  0.0_f32,  0.0_f32],
    [-1.52716972e-03_f32,  4.89440979e-03_f32, -1.37986140e-02_f32,  9.99566019e-01_f32,  1.43324630e-02_f32, -5.04977861e-03_f32,  1.59806875e-03_f32, -1.53720266e-05_f32],
    [-2.98102759e-03_f32,  9.62480903e-03_f32, -2.70525701e-02_f32,  9.98265207e-01_f32,  2.91867722e-02_f32, -1.02456072e-02_f32,  3.26429331e-03_f32, -6.18925696e-05_f32],
    [-4.35949396e-03_f32,  1.41832493e-02_f32, -3.97522934e-02_f32,  9.96100724e-01_f32,  4.45497856e-02_f32, -1.55775193e-02_f32,  4.99560591e-03_f32, -1.40056974e-04_f32],
    [-5.66082122e-03_f32,  1.85624864e-02_f32, -5.18894643e-02_f32,  9.93077040e-01_f32,  6.04072548e-02_f32, -2.10349094e-02_f32,  6.78861700e-03_f32, -2.50208366e-04_f32],
    [-6.88359141e-03_f32,  2.27559786e-02_f32, -6.34570047e-02_f32,  9.89200234e-01_f32,  7.67438337e-02_f32, -2.66065504e-02_f32,  8.63961782e-03_f32, -3.92533548e-04_f32],
    [-8.02670885e-03_f32,  2.67578904e-02_f32, -7.44490921e-02_f32,  9.84477878e-01_f32,  9.35431346e-02_f32, -3.22806127e-02_f32,  1.05445869e-02_f32, -5.67059265e-04_f32],
    [-9.08939913e-03_f32,  3.05630844e-02_f32, -8.48611221e-02_f32,  9.78918850e-01_f32,  1.10787719e-01_f32, -3.80446836e-02_f32,  1.24991946e-02_f32, -7.73649197e-04_f32],
    [-1.00711985e-02_f32,  3.41671258e-02_f32, -9.46897417e-02_f32,  9.72533643e-01_f32,  1.28459170e-01_f32, -4.38857749e-02_f32,  1.44988075e-02_f32, -1.01200165e-03_f32],
    [-1.09719476e-02_f32,  3.75662707e-02_f32, -1.03932805e-01_f32,  9.65333939e-01_f32,  1.46538064e-01_f32, -4.97903638e-02_f32,  1.65385026e-02_f32, -1.28164771e-03_f32],
    [-1.17917852e-02_f32,  4.07574549e-02_f32, -1.12589352e-01_f32,  9.57332850e-01_f32,  1.65004119e-01_f32, -5.57443947e-02_f32,  1.86130702e-02_f32, -1.58195000e-03_f32],
    [-1.25311343e-02_f32,  4.37382907e-02_f32, -1.20659620e-01_f32,  9.48544800e-01_f32,  1.83836073e-01_f32, -6.17333241e-02_f32,  2.07170229e-02_f32, -1.91210199e-03_f32],
    [-1.31906979e-02_f32,  4.65070456e-02_f32, -1.28144979e-01_f32,  9.38985407e-01_f32,  2.03011870e-01_f32, -6.77421242e-02_f32,  2.28446107e-02_f32, -2.27112835e-03_f32],
    [-1.37714418e-02_f32,  4.90626395e-02_f32, -1.35047942e-01_f32,  9.28671539e-01_f32,  2.22508594e-01_f32, -7.37553388e-02_f32,  2.49898341e-02_f32, -2.65788566e-03_f32],
    [-1.42745888e-02_f32,  5.14046177e-02_f32, -1.41372129e-01_f32,  9.17621195e-01_f32,  2.42302582e-01_f32, -7.97570571e-02_f32,  2.71464474e-02_f32, -3.07106343e-03_f32],
    [-1.47016011e-02_f32,  5.35331480e-02_f32, -1.47122219e-01_f32,  9.05853510e-01_f32,  2.62369394e-01_f32, -8.57310146e-02_f32,  2.93079820e-02_f32, -3.50918598e-03_f32],
    [-1.50541747e-02_f32,  5.54489829e-02_f32, -1.52303904e-01_f32,  8.93388569e-01_f32,  2.82683939e-01_f32, -9.16605666e-02_f32,  3.14677507e-02_f32, -3.97061603e-03_f32],
    [-1.53342169e-02_f32,  5.71534596e-02_f32, -1.56923935e-01_f32,  8.80247712e-01_f32,  3.03220421e-01_f32, -9.75287333e-02_f32,  3.36188711e-02_f32, -4.45355615e-03_f32],
    [-1.55438427e-02_f32,  5.86484671e-02_f32, -1.60989985e-01_f32,  8.66452873e-01_f32,  3.23952496e-01_f32, -1.03318244e-01_f32,  3.57542820e-02_f32, -4.95605404e-03_f32],
    [-1.56853534e-02_f32,  5.99364266e-02_f32, -1.64510667e-01_f32,  8.52027237e-01_f32,  3.44853163e-01_f32, -1.09011553e-01_f32,  3.78667526e-02_f32, -5.47600724e-03_f32],
    [-1.57612264e-02_f32,  6.10202700e-02_f32, -1.67495504e-01_f32,  8.36994648e-01_f32,  3.65894943e-01_f32, -1.14590876e-01_f32,  3.99488993e-02_f32, -6.01116521e-03_f32],
    [-1.57741029e-02_f32,  6.19034208e-02_f32, -1.69954836e-01_f32,  8.21379781e-01_f32,  3.87049884e-01_f32, -1.20038241e-01_f32,  4.19932194e-02_f32, -6.55913958e-03_f32],
    [-1.57267638e-02_f32,  6.25897646e-02_f32, -1.71899825e-01_f32,  8.05208027e-01_f32,  4.08289611e-01_f32, -1.25335500e-01_f32,  4.39920798e-02_f32, -7.11740647e-03_f32],
    [-1.56221278e-02_f32,  6.30836189e-02_f32, -1.73342422e-01_f32,  7.88505554e-01_f32,  4.29585278e-01_f32, -1.30464360e-01_f32,  4.59377766e-02_f32, -7.68331392e-03_f32],
    [-1.54632302e-02_f32,  6.33897185e-02_f32, -1.74295276e-01_f32,  7.71299005e-01_f32,  4.50907797e-01_f32, -1.35406449e-01_f32,  4.78225127e-02_f32, -8.25409219e-03_f32],
    [-1.52532076e-02_f32,  6.35131970e-02_f32, -1.74771726e-01_f32,  7.53615797e-01_f32,  4.72227663e-01_f32, -1.40143320e-01_f32,  4.96384539e-02_f32, -8.82685557e-03_f32],
    [-1.49952862e-02_f32,  6.34595379e-02_f32, -1.74785748e-01_f32,  7.35483706e-01_f32,  4.93515223e-01_f32, -1.44656524e-01_f32,  5.13777249e-02_f32, -9.39861964e-03_f32],
    [-1.46927666e-02_f32,  6.32345676e-02_f32, -1.74351916e-01_f32,  7.16931045e-01_f32,  5.14740527e-01_f32, -1.48927599e-01_f32,  5.30324429e-02_f32, -9.96629987e-03_f32],
    [-1.43490098e-02_f32,  6.28444105e-02_f32, -1.73485368e-01_f32,  6.97986603e-01_f32,  5.35873532e-01_f32, -1.52938157e-01_f32,  5.45947403e-02_f32, -1.05267288e-02_f32],
    [-1.39674228e-02_f32,  6.22954965e-02_f32, -1.72201723e-01_f32,  6.78679466e-01_f32,  5.56883991e-01_f32, -1.56669900e-01_f32,  5.60567863e-02_f32, -1.10766636e-02_f32],
    [-1.35514438e-02_f32,  6.15944974e-02_f32, -1.70517102e-01_f32,  6.59039080e-01_f32,  5.77741623e-01_f32, -1.60104647e-01_f32,  5.74108027e-02_f32, -1.16127953e-02_f32],
    [-1.31045319e-02_f32,  6.07483238e-02_f32, -1.68448016e-01_f32,  6.39095068e-01_f32,  5.98416209e-01_f32, -1.63224399e-01_f32,  5.86491004e-02_f32, -1.21317599e-02_f32],
    [-1.26301516e-02_f32,  5.97640909e-02_f32, -1.66011363e-01_f32,  6.18877411e-01_f32,  6.18877411e-01_f32, -1.66011363e-01_f32,  5.97640909e-02_f32, -1.26301516e-02_f32],
    [-1.21317599e-02_f32,  5.86491004e-02_f32, -1.63224399e-01_f32,  5.98416209e-01_f32,  6.39095068e-01_f32, -1.68448016e-01_f32,  6.07483238e-02_f32, -1.31045319e-02_f32],
    [-1.16127953e-02_f32,  5.74108027e-02_f32, -1.60104647e-01_f32,  5.77741623e-01_f32,  6.59039080e-01_f32, -1.70517102e-01_f32,  6.15944974e-02_f32, -1.35514438e-02_f32],
    [-1.10766636e-02_f32,  5.60567863e-02_f32, -1.56669900e-01_f32,  5.56883991e-01_f32,  6.78679466e-01_f32, -1.72201723e-01_f32,  6.22954965e-02_f32, -1.39674228e-02_f32],
    [-1.05267288e-02_f32,  5.45947403e-02_f32, -1.52938157e-01_f32,  5.35873532e-01_f32,  6.97986603e-01_f32, -1.73485368e-01_f32,  6.28444105e-02_f32, -1.43490098e-02_f32],
    [-9.96629987e-03_f32,  5.30324429e-02_f32, -1.48927599e-01_f32,  5.14740527e-01_f32,  7.16931045e-01_f32, -1.74351916e-01_f32,  6.32345676e-02_f32, -1.46927666e-02_f32],
    [-9.39861964e-03_f32,  5.13777249e-02_f32, -1.44656524e-01_f32,  4.93515223e-01_f32,  7.35483706e-01_f32, -1.74785748e-01_f32,  6.34595379e-02_f32, -1.49952862e-02_f32],
    [-8.82685557e-03_f32,  4.96384539e-02_f32, -1.40143320e-01_f32,  4.72227663e-01_f32,  7.53615797e-01_f32, -1.74771726e-01_f32,  6.35131970e-02_f32, -1.52532076e-02_f32],
    [-8.25409219e-03_f32,  4.78225127e-02_f32, -1.35406449e-01_f32,  4.50907797e-01_f32,  7.71299005e-01_f32, -1.74295276e-01_f32,  6.33897185e-02_f32, -1.54632302e-02_f32],
    [-7.68331392e-03_f32,  4.59377766e-02_f32, -1.30464360e-01_f32,  4.29585278e-01_f32,  7.88505554e-01_f32, -1.73342422e-01_f32,  6.30836189e-02_f32, -1.56221278e-02_f32],
    [-7.11740647e-03_f32,  4.39920798e-02_f32, -1.25335500e-01_f32,  4.08289611e-01_f32,  8.05208027e-01_f32, -1.71899825e-01_f32,  6.25897646e-02_f32, -1.57267638e-02_f32],
    [-6.55913958e-03_f32,  4.19932194e-02_f32, -1.20038241e-01_f32,  3.87049884e-01_f32,  8.21379781e-01_f32, -1.69954836e-01_f32,  6.19034208e-02_f32, -1.57741029e-02_f32],
    [-6.01116521e-03_f32,  3.99488993e-02_f32, -1.14590876e-01_f32,  3.65894943e-01_f32,  8.36994648e-01_f32, -1.67495504e-01_f32,  6.10202700e-02_f32, -1.57612264e-02_f32],
    [-5.47600724e-03_f32,  3.78667526e-02_f32, -1.09011553e-01_f32,  3.44853163e-01_f32,  8.52027237e-01_f32, -1.64510667e-01_f32,  5.99364266e-02_f32, -1.56853534e-02_f32],
    [-4.95605404e-03_f32,  3.57542820e-02_f32, -1.03318244e-01_f32,  3.23952496e-01_f32,  8.66452873e-01_f32, -1.60989985e-01_f32,  5.86484671e-02_f32, -1.55438427e-02_f32],
    [-4.45355615e-03_f32,  3.36188711e-02_f32, -9.75287333e-02_f32,  3.03220421e-01_f32,  8.80247712e-01_f32, -1.56923935e-01_f32,  5.71534596e-02_f32, -1.53342169e-02_f32],
    [-3.97061603e-03_f32,  3.14677507e-02_f32, -9.16605666e-02_f32,  2.82683939e-01_f32,  8.93388569e-01_f32, -1.52303904e-01_f32,  5.54489829e-02_f32, -1.50541747e-02_f32],
    [-3.50918598e-03_f32,  2.93079820e-02_f32, -8.57310146e-02_f32,  2.62369394e-01_f32,  9.05853510e-01_f32, -1.47122219e-01_f32,  5.35331480e-02_f32, -1.47016011e-02_f32],
    [-3.07106343e-03_f32,  2.71464474e-02_f32, -7.97570571e-02_f32,  2.42302582e-01_f32,  9.17621195e-01_f32, -1.41372129e-01_f32,  5.14046177e-02_f32, -1.42745888e-02_f32],
    [-2.65788566e-03_f32,  2.49898341e-02_f32, -7.37553388e-02_f32,  2.22508594e-01_f32,  9.28671539e-01_f32, -1.35047942e-01_f32,  4.90626395e-02_f32, -1.37714418e-02_f32],
    [-2.27112835e-03_f32,  2.28446107e-02_f32, -6.77421242e-02_f32,  2.03011870e-01_f32,  9.38985407e-01_f32, -1.28144979e-01_f32,  4.65070456e-02_f32, -1.31906979e-02_f32],
    [-1.91210199e-03_f32,  2.07170229e-02_f32, -6.17333241e-02_f32,  1.83836073e-01_f32,  9.48544800e-01_f32, -1.20659620e-01_f32,  4.37382907e-02_f32, -1.25311343e-02_f32],
    [-1.58195000e-03_f32,  1.86130702e-02_f32, -5.57443947e-02_f32,  1.65004119e-01_f32,  9.57332850e-01_f32, -1.12589352e-01_f32,  4.07574549e-02_f32, -1.17917852e-02_f32],
    [-1.28164771e-03_f32,  1.65385026e-02_f32, -4.97903638e-02_f32,  1.46538064e-01_f32,  9.65333939e-01_f32, -1.03932805e-01_f32,  3.75662707e-02_f32, -1.09719476e-02_f32],
    [-1.01200165e-03_f32,  1.44988075e-02_f32, -4.38857749e-02_f32,  1.28459170e-01_f32,  9.72533643e-01_f32, -9.46897417e-02_f32,  3.41671258e-02_f32, -1.00711985e-02_f32],
    [-7.73649197e-04_f32,  1.24991946e-02_f32, -3.80446836e-02_f32,  1.10787719e-01_f32,  9.78918850e-01_f32, -8.48611221e-02_f32,  3.05630844e-02_f32, -9.08939913e-03_f32],
    [-5.67059265e-04_f32,  1.05445869e-02_f32, -3.22806127e-02_f32,  9.35431346e-02_f32,  9.84477878e-01_f32, -7.44490921e-02_f32,  2.67578904e-02_f32, -8.02670885e-03_f32],
    [-3.92533548e-04_f32,  8.63961782e-03_f32, -2.66065504e-02_f32,  7.67438337e-02_f32,  9.89200234e-01_f32, -6.34570047e-02_f32,  2.27559786e-02_f32, -6.88359141e-03_f32],
    [-2.50208366e-04_f32,  6.78861700e-03_f32, -2.10349094e-02_f32,  6.04072548e-02_f32,  9.93077040e-01_f32, -5.18894643e-02_f32,  1.85624864e-02_f32, -5.66082122e-03_f32],
    [-1.40056974e-04_f32,  4.99560591e-03_f32, -1.55775193e-02_f32,  4.45497856e-02_f32,  9.96100724e-01_f32, -3.97522934e-02_f32,  1.41832493e-02_f32, -4.35949396e-03_f32],
    [-6.18925696e-05_f32,  3.26429331e-03_f32, -1.02456072e-02_f32,  2.91867722e-02_f32,  9.98265207e-01_f32, -2.70525701e-02_f32,  9.62480903e-03_f32, -2.98102759e-03_f32],
    [-1.53720266e-05_f32,  1.59806875e-03_f32, -5.04977861e-03_f32,  1.43324630e-02_f32,  9.99566019e-01_f32, -1.37986140e-02_f32,  4.89440979e-03_f32, -1.52716972e-03_f32],
    [ 0.0_f32,  0.0_f32,  0.0_f32,  0.0_f32,  1.00000000e+00_f32,  0.0_f32,  0.0_f32,  0.0_f32],
];

/// Resample and mix `params.frames` output frames into `params.dst`.
///
/// Caller guarantees `freq_adjust_num > 0`, `freq_adjust_den > 0`, `freq_acc_start >= 0`,
/// and `freq_adjust_num != freq_adjust_den`.
pub(crate) fn mix_resample(
    params: &mut MixParams<'_>,
    freq_adjust_num: i64,
    freq_adjust_den: i64,
    freq_acc_start: i64,
) {
    let steep_downsample = (freq_adjust_num as i128) > 2 * (freq_adjust_den as i128);
    if steep_downsample {
        mix_resample_linear(params, freq_adjust_num, freq_adjust_den, freq_acc_start);
    } else {
        mix_resample_lanczos4(params, freq_adjust_num, freq_adjust_den, freq_acc_start);
    }
}

/// 8-tap Lanczos-4 polyphase resampler for upsampling and mild downsampling (`num <= 2 * den`).
fn mix_resample_lanczos4(
    params: &mut MixParams<'_>,
    freq_adjust_num: i64,
    freq_adjust_den: i64,
    freq_acc_start: i64,
) {
    let frames = params.frames;
    let src_channels = params.src_channels;
    let dst_channels = params.dst_channels;
    let block_align = params.src_block_align;
    let frame_bytes = src_channels * params.format.bytes_per_sample();
    let main_len = params.main.len();

    let committed_samples: i64 = match params.committed {
        Some(c) if params.committed_mixpos < c.len() => {
            ((c.len() - params.committed_mixpos) / block_align) as i64
        }
        _ => 0,
    };

    let den_u = freq_adjust_den as u64;
    let step_int = freq_adjust_num / freq_adjust_den;
    let step_rem_u = (freq_adjust_num % freq_adjust_den) as u64;
    let mut ipos = freq_acc_start / freq_adjust_den;
    let mut rem_u = (freq_acc_start % freq_adjust_den) as u64;
    let inv_den_64 = (POLYPHASE_PHASES as f64) / (freq_adjust_den as f64);

    let span_bytes = 7 * block_align + frame_bytes;

    for i in 0..frames {
        let phase_f = (rem_u as f64) * inv_den_64;
        let phase_idx = (phase_f as usize).min(POLYPHASE_PHASES - 1);
        let phase_rem = (phase_f - phase_idx as f64).clamp(0.0, 1.0) as f32;
        let one_minus = 1.0 - phase_rem;

        let row0 = &LANCZOS4_TABLE[phase_idx];
        let row1 = &LANCZOS4_TABLE[phase_idx + 1];
        let mut weights = [0.0_f32; POLYPHASE_TAPS];
        for k in 0..POLYPHASE_TAPS {
            weights[k] = row0[k] * one_minus + row1[k] * phase_rem;
        }

        let first_idx = ipos - 3;
        let base_byte = (params.sec_mixpos as i128) + (first_idx as i128) * (block_align as i128);

        let mut accum = [0.0_f32; 8];

        // Fast interior path: all 8 tap frames lie contiguously in `main`.
        if first_idx >= committed_samples
            && base_byte >= 0
            && (base_byte as u128) + (span_bytes as u128) <= (main_len as u128)
        {
            let base = base_byte as usize;
            let main = params.main;
            match src_channels {
                1 => {
                    let mut sum0 = 0.0_f32;
                    for (k, &w) in weights.iter().enumerate() {
                        let off = base + k * block_align;
                        let s = decode_frame(params.format, 1, &main[off..off + frame_bytes]);
                        sum0 += s[0] * w;
                    }
                    accum[0] = sum0;
                }
                2 => {
                    let mut sum0 = 0.0_f32;
                    let mut sum1 = 0.0_f32;
                    for (k, &w) in weights.iter().enumerate() {
                        let off = base + k * block_align;
                        let s = decode_frame(params.format, 2, &main[off..off + frame_bytes]);
                        sum0 += s[0] * w;
                        sum1 += s[1] * w;
                    }
                    accum[0] = sum0;
                    accum[1] = sum1;
                }
                _ => {
                    for (k, &w) in weights.iter().enumerate() {
                        let off = base + k * block_align;
                        let s = decode_frame(
                            params.format,
                            src_channels,
                            &main[off..off + frame_bytes],
                        );
                        for ch in 0..src_channels {
                            accum[ch] += s[ch] * w;
                        }
                    }
                }
            }
        } else {
            // General boundary path: handles committed prefix, negative indices,
            // wraparound for looping buffers, and zero-padding for non-looping tails.
            for (k, &w) in weights.iter().enumerate() {
                let s = read_source_frame(params, committed_samples, first_idx + k as i64);
                for ch in 0..src_channels {
                    accum[ch] += s[ch] * w;
                }
            }
        }

        let dst_frame = &mut params.dst[i * dst_channels..(i + 1) * dst_channels];
        params
            .channel_map
            .mix_frame(&accum, dst_frame, params.apply_volume, &params.vols);

        ipos += step_int;
        rem_u += step_rem_u;
        if rem_u >= den_u {
            rem_u -= den_u;
            ipos += 1;
        }
    }
}

/// Clean 2-tap linear interpolation fallback for steep downsampling (`num > 2 * den`).
fn mix_resample_linear(
    params: &mut MixParams<'_>,
    freq_adjust_num: i64,
    freq_adjust_den: i64,
    freq_acc_start: i64,
) {
    let frames = params.frames;
    let src_channels = params.src_channels;
    let dst_channels = params.dst_channels;
    let block_align = params.src_block_align;

    let committed_samples: i64 = match params.committed {
        Some(c) if params.committed_mixpos < c.len() => {
            ((c.len() - params.committed_mixpos) / block_align) as i64
        }
        _ => 0,
    };

    let den_u = freq_adjust_den as u64;
    let step_int = freq_adjust_num / freq_adjust_den;
    let step_rem_u = (freq_adjust_num % freq_adjust_den) as u64;
    let mut ipos = freq_acc_start / freq_adjust_den;
    let mut rem_u = (freq_acc_start % freq_adjust_den) as u64;
    let inv_den = 1.0 / (freq_adjust_den as f64);

    for i in 0..frames {
        let alpha = ((rem_u as f64) * inv_den) as f32;
        let one_minus = 1.0 - alpha;

        let f0 = read_source_frame(params, committed_samples, ipos);
        let f1 = read_source_frame(params, committed_samples, ipos + 1);
        let mut accum = [0.0_f32; 8];
        for ch in 0..src_channels {
            accum[ch] = f0[ch] * one_minus + f1[ch] * alpha;
        }

        let dst_frame = &mut params.dst[i * dst_channels..(i + 1) * dst_channels];
        params
            .channel_map
            .mix_frame(&accum, dst_frame, params.apply_volume, &params.vols);

        ipos += step_int;
        rem_u += step_rem_u;
        if rem_u >= den_u {
            rem_u -= den_u;
            ipos += 1;
        }
    }
}

/// Read one source frame at logical offset `idx` relative to the start of the mix call.
#[inline]
fn read_source_frame(params: &MixParams<'_>, committed_samples: i64, idx: i64) -> [f32; 8] {
    let block_align = params.src_block_align;
    let frame_bytes = params.src_channels * params.format.bytes_per_sample();

    if let Some(committed) = params.committed {
        if idx >= 0 && idx < committed_samples {
            let off = params.committed_mixpos + (idx as usize) * block_align;
            return decode_frame(
                params.format,
                params.src_channels,
                &committed[off..off + frame_bytes],
            );
        }
        if idx < 0 {
            let c_byte = (params.committed_mixpos as i128) + (idx as i128) * (block_align as i128);
            if c_byte >= 0 && (c_byte as u128) + (frame_bytes as u128) <= (committed.len() as u128)
            {
                let off = c_byte as usize;
                return decode_frame(
                    params.format,
                    params.src_channels,
                    &committed[off..off + frame_bytes],
                );
            }
            if !params.looping {
                let main_byte =
                    (params.sec_mixpos as i128) + (idx as i128) * (block_align as i128);
                if main_byte < 0 {
                    if committed_samples > 0 {
                        let off = params.committed_mixpos;
                        return decode_frame(
                            params.format,
                            params.src_channels,
                            &committed[off..off + frame_bytes],
                        );
                    }
                    return read_main_frame(params, 0, frame_bytes);
                }
            }
        }
    }

    let main_byte = (params.sec_mixpos as i128) + (idx as i128) * (block_align as i128);
    read_main_frame(params, main_byte, frame_bytes)
}

/// Read one source frame from `params.main` at signed byte offset `byte_pos`.
#[inline]
fn read_main_frame(params: &MixParams<'_>, byte_pos: i128, frame_bytes: usize) -> [f32; 8] {
    let main = params.main;
    let main_len = main.len();
    if main_len == 0 {
        return [0.0; 8];
    }

    if params.looping {
        let wrapped = byte_pos.rem_euclid(main_len as i128) as usize;
        if wrapped + frame_bytes <= main_len {
            decode_frame(
                params.format,
                params.src_channels,
                &main[wrapped..wrapped + frame_bytes],
            )
        } else {
            let mut tmp = [0u8; 32];
            for (b_idx, slot) in tmp.iter_mut().take(frame_bytes).enumerate() {
                *slot = main[(wrapped + b_idx) % main_len];
            }
            decode_frame(params.format, params.src_channels, &tmp[..frame_bytes])
        }
    } else if byte_pos < 0 {
        // Clamp pre-start negative taps to frame 0 so DC signals have zero start ringing.
        if frame_bytes <= main_len {
            decode_frame(params.format, params.src_channels, &main[..frame_bytes])
        } else {
            [0.0; 8]
        }
    } else if byte_pos + (frame_bytes as i128) > (main_len as i128) {
        // Non-looping tail beyond buffer end is silent.
        [0.0; 8]
    } else {
        let off = byte_pos as usize;
        decode_frame(
            params.format,
            params.src_channels,
            &main[off..off + frame_bytes],
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lanczos4_table_matches_exact_formula_and_unity_dc() {
        let sinc = |x: f64| -> f64 {
            if x == 0.0 {
                1.0
            } else {
                let px = std::f64::consts::PI * x;
                px.sin() / px
            }
        };
        let lanczos4 = |x: f64| -> f64 {
            if x.abs() >= 4.0 {
                0.0
            } else {
                sinc(x) * sinc(x / 4.0)
            }
        };

        for (p, row) in LANCZOS4_TABLE.iter().enumerate() {
            let sum: f32 = row.iter().copied().sum();
            assert!(
                (sum - 1.0).abs() < 1e-6,
                "phase {p} DC sum = {sum}, expected 1.0"
            );

            if p == 0 {
                assert_eq!(*row, [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0]);
            } else if p == POLYPHASE_PHASES {
                assert_eq!(*row, [0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0]);
            } else {
                let alpha = (p as f64) / (POLYPHASE_PHASES as f64);
                let mut raw = [0.0_f64; POLYPHASE_TAPS];
                for (k, slot) in raw.iter_mut().enumerate() {
                    *slot = lanczos4((k as f64 - 3.0) - alpha);
                }
                let raw_sum: f64 = raw.iter().sum();
                for (k, &actual) in row.iter().enumerate() {
                    let expected = (raw[k] / raw_sum) as f32;
                    assert!(
                        (actual - expected).abs() < 1e-6,
                        "phase {p} tap {k}: actual={actual}, expected={expected}"
                    );
                }
            }
        }
    }
}
