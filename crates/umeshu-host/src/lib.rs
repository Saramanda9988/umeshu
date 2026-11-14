//! App 进程内的原生部分，通过 JNI 暴露给 Kotlin 外壳。
//!
//! 负责（见设计文档 3、4.1、4.4、4.8）：
//! - 会话监管：准备 prefix、从 `nativeLibraryDir` exec 游戏进程组、前后台切换时
//!   SIGSTOP / SIGCONT、崩溃回收与兼容性报告。
//! - 合成器：接收游戏帧，未开超分时经 `ASurfaceControl` 零拷贝交给系统合成，
//!   开超分时只在新帧到来时计算；请求刷新率、上报 ADPF 工作量。
//! - 输入：把触摸手势转换为鼠标与键盘事件，处理 IME。
//!
//! 不负责：游戏库、元数据刮削等产品功能（由 LunaBox 应用层负责），
//! 以及 Android 组件本身（Activity、前台服务、权限、SAF，在 Kotlin 外壳中）。
