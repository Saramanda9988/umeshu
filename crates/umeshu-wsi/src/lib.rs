//! Vulkan layer：把 DXVK 的交换链换成建在 `AHardwareBuffer` 上的图像，
//! 连同 fence 交给 App 进程合成（见设计文档 4.3）。
//!
//! 运行在游戏进程内，插在 DXVK 与 Adreno 7xx 驱动（Turnip 或高通系统驱动）之间。
//!
//! 负责：交换链创建与重建、帧提交、相同帧去重、无输入或静止时的 Present 限速；
//! 使用高通系统驱动时，还负责 BC1~BC7 纹理的软解。
//! 不负责：超分与最终合成（在 App 侧的 `umeshu-host`），GDI/DDraw 窗口（在 Wine 显示驱动）。
//!
//! 约束：不得安装信号处理器、不得创建常驻线程以外的运行时，以免干扰 Wine 与 FEX。
