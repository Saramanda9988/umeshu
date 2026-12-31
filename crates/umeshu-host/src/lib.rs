//! 宿主侧跨平台原生组件，负责 Surface 会话、视口与触控映射、控制通信、
//! Wine 注册表离线修补、prefix 存储与文件落地操作。

pub mod diagnostic_wire;
pub mod diagnostics;
pub mod disc_image;
pub mod ffi;
pub mod geometry;
mod gm_dls;
pub mod paths;
pub mod prefix_links;
pub mod prefix_ops;
pub mod prefix_store;
pub mod session;
pub mod transport;
pub mod wine_registry;
