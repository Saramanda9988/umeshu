//! 宿主侧 Unix socket 传输：监听、按包头分帧、经 `SCM_RIGHTS` 收发 fd、握手。
//!
//! 每条消息是“16 字节包头 + 负载”，附带的 fd 随该消息的第一次 `sendmsg` 一起发出。
//! 接收端每次只读“恰好一个包头”或“恰好一个负载”，因此不会跨消息读取；
//! 读到的 fd 先进入待领队列，消息读完后按包头的 `attached_fds` 领走。
//!
//! 只依赖通用 POSIX 接口，桌面（macOS / Linux）上可直接测试。

use std::collections::VecDeque;
use std::fmt;
use std::io;
use std::mem;
use std::os::fd::{AsFd, AsRawFd, BorrowedFd, FromRawFd, OwnedFd, RawFd};
use std::os::unix::fs::FileTypeExt;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};

use umeshu_protocol::{
    ClientRole, HandshakeAckPayload, HandshakePayload, MAX_MESSAGE_SIZE, MessageKind, PacketHeader,
    Payload, ProtocolError, decode_header, decode_payload, encode_message,
};

/// 单条消息允许附带的最大 fd 数（AHB + fence）。
pub const MAX_ATTACHED_FDS: usize = 2;

/// 接收侧控制缓冲容量：比协议上限宽松，便于识别并拒绝多发 fd 的对端，
/// 而不是让内核静默截断（被截断的 fd 会泄漏到对端看不到的地方）。
const RECV_CMSG_CAPACITY: usize = 128;

/// 发送侧控制缓冲容量，足以容纳 [`MAX_ATTACHED_FDS`] 个 fd 的 `CMSG_SPACE`。
const SEND_CMSG_CAPACITY: usize = 64;

#[cfg(any(target_os = "linux", target_os = "android"))]
const SEND_FLAGS: libc::c_int = libc::MSG_NOSIGNAL;
#[cfg(not(any(target_os = "linux", target_os = "android")))]
const SEND_FLAGS: libc::c_int = 0;

#[cfg(any(target_os = "linux", target_os = "android"))]
const RECV_FLAGS: libc::c_int = libc::MSG_CMSG_CLOEXEC;
#[cfg(not(any(target_os = "linux", target_os = "android")))]
const RECV_FLAGS: libc::c_int = 0;

/// 按 `cmsghdr` 对齐的控制消息缓冲。
#[repr(C, align(8))]
struct CmsgBuffer<const N: usize>([u8; N]);

/// 传输层错误。
#[derive(Debug)]
pub enum TransportError {
    /// 系统调用失败。
    Io(io::Error),
    /// 包头或负载校验失败（含协议版本不一致）。
    Protocol(ProtocolError),
    /// 对端在消息边界处正常关闭连接。
    PeerClosed,
    /// 包头声明的负载超过 [`MAX_MESSAGE_SIZE`]。
    PayloadTooLarge(u32),
    /// 附带 fd 超过 [`MAX_ATTACHED_FDS`]，或控制消息被截断。
    TooManyFds(usize),
    /// 包头声明的 fd 个数与实际收到的不一致。
    FdCountMismatch {
        /// 包头声明的个数。
        declared: usize,
        /// 实际收到的个数。
        received: usize,
    },
    /// 收到当前阶段不应出现的消息类型。
    UnexpectedMessage(MessageKind),
    /// 握手中的客户端角色未知。
    UnknownRole(u32),
}

impl fmt::Display for TransportError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Io(err) => write!(f, "socket I/O 失败: {err}"),
            Self::Protocol(err) => write!(f, "协议校验失败: {err:?}"),
            Self::PeerClosed => f.write_str("对端已关闭连接"),
            Self::PayloadTooLarge(len) => write!(f, "负载过大: {len} 字节"),
            Self::TooManyFds(n) => write!(f, "附带 fd 过多: {n}"),
            Self::FdCountMismatch { declared, received } => {
                write!(f, "fd 个数不符: 声明 {declared}，收到 {received}")
            }
            Self::UnexpectedMessage(kind) => write!(f, "意外的消息类型: {kind:?}"),
            Self::UnknownRole(role) => write!(f, "未知的客户端角色: {role}"),
        }
    }
}

impl std::error::Error for TransportError {}

impl From<io::Error> for TransportError {
    fn from(err: io::Error) -> Self {
        Self::Io(err)
    }
}

impl From<ProtocolError> for TransportError {
    fn from(err: ProtocolError) -> Self {
        Self::Protocol(err)
    }
}

/// 按协议定义解析握手角色。
#[must_use]
pub const fn client_role_from_raw(raw: u32) -> Option<ClientRole> {
    ClientRole::from_raw(raw)
}

/// 一条完整收到的消息：原始字节 + 随附 fd。
#[derive(Debug)]
pub struct ReceivedMessage {
    /// 已校验的包头。
    pub header: PacketHeader,
    /// 消息类型。
    pub kind: MessageKind,
    /// 随消息收到的 fd，顺序与发送端一致。
    pub fds: Vec<OwnedFd>,
    buf: [u8; MAX_MESSAGE_SIZE],
    len: usize,
}

impl ReceivedMessage {
    /// 包头 + 负载的原始字节。
    #[must_use]
    pub fn bytes(&self) -> &[u8] {
        &self.buf[..self.len]
    }

    /// 按类型取出负载，校验类型与长度。
    pub fn payload<P: Payload>(&self) -> Result<P, ProtocolError> {
        decode_payload(self.bytes())
    }
}

/// 一条已建立的连接（每个游戏侧客户端一条）。
#[derive(Debug)]
pub struct Connection {
    stream: UnixStream,
    pending_fds: VecDeque<OwnedFd>,
    buf: [u8; MAX_MESSAGE_SIZE],
    filled: usize,
}

impl Connection {
    /// 包装已连接的流。
    pub fn new(stream: UnixStream) -> io::Result<Self> {
        disable_sigpipe(stream.as_fd())?;
        Ok(Self {
            stream,
            pending_fds: VecDeque::new(),
            buf: [0; MAX_MESSAGE_SIZE],
            filled: 0,
        })
    }

    /// 设置单次读取的超时；超时后可再次调用 `recv` 接着读取同一条消息。
    pub fn set_read_timeout(&self, timeout: Option<std::time::Duration>) -> io::Result<()> {
        self.stream.set_read_timeout(timeout)
    }

    /// 底层 socket，用于注册到事件循环（poll / `ALooper`）。
    #[must_use]
    pub fn socket(&self) -> BorrowedFd<'_> {
        self.stream.as_fd()
    }

    /// 编码并发送一条消息，`fds` 经 `SCM_RIGHTS` 随消息发出。
    pub fn send<P: Payload>(
        &mut self,
        payload: &P,
        fds: &[BorrowedFd<'_>],
    ) -> Result<(), TransportError> {
        if fds.len() > MAX_ATTACHED_FDS {
            return Err(TransportError::TooManyFds(fds.len()));
        }
        let mut buf = [0u8; MAX_MESSAGE_SIZE];
        // fds.len() <= MAX_ATTACHED_FDS，转换不会截断。
        let len = encode_message(payload, fds.len() as u16, &mut buf)?;
        let first = send_with_fds(self.stream.as_fd(), &buf[..len], fds)?;
        let mut sent = first;
        while sent < len {
            sent += send_with_fds(self.stream.as_fd(), &buf[sent..len], &[])?;
        }
        Ok(())
    }

    /// 阻塞读取下一条完整消息。
    pub fn recv(&mut self) -> Result<ReceivedMessage, TransportError> {
        self.read_until(PacketHeader::SIZE)?;
        let (header, kind) = decode_header(&self.buf[..PacketHeader::SIZE])?;
        let total = PacketHeader::SIZE.saturating_add(header.payload_len as usize);
        if total > MAX_MESSAGE_SIZE {
            return Err(TransportError::PayloadTooLarge(header.payload_len));
        }
        let declared = usize::from(header.attached_fds);
        if declared > MAX_ATTACHED_FDS {
            return Err(TransportError::TooManyFds(declared));
        }
        self.read_until(total)?;
        self.filled = 0;
        // 只按消息边界读取，fd 不会属于后续消息；数量对不上即协议违规。
        if self.pending_fds.len() != declared {
            let received = self.pending_fds.len();
            self.pending_fds.clear();
            return Err(TransportError::FdCountMismatch { declared, received });
        }
        Ok(ReceivedMessage {
            header,
            kind,
            fds: self.pending_fds.drain(..).collect(),
            buf: self.buf,
            len: total,
        })
    }

    fn read_until(&mut self, end: usize) -> Result<(), TransportError> {
        while self.filled < end {
            let n = recv_with_fds(
                self.stream.as_fd(),
                &mut self.buf[self.filled..end],
                &mut self.pending_fds,
            )?;
            if n == 0 {
                return Err(if self.filled == 0 {
                    TransportError::PeerClosed
                } else {
                    TransportError::Io(io::ErrorKind::UnexpectedEof.into())
                });
            }
            self.filled += n;
        }
        Ok(())
    }
}

/// 握手成功后得到的对端信息。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PeerInfo {
    /// 对端自报的 PID。
    pub pid: u32,
    /// 对端角色。
    pub role: ClientRole,
}

/// 服务端握手：读取 `Handshake`、校验版本与角色，回复 `HandshakeAck`。
///
/// 版本不一致时 [`decode_header`] 已返回错误，调用方直接关闭连接即可。
pub fn accept_handshake(
    conn: &mut Connection,
    ack: &HandshakeAckPayload,
) -> Result<PeerInfo, TransportError> {
    let msg = conn.recv()?;
    if msg.kind != MessageKind::Handshake {
        return Err(TransportError::UnexpectedMessage(msg.kind));
    }
    let hello: HandshakePayload = msg.payload()?;
    let role = client_role_from_raw(hello.client_role)
        .ok_or(TransportError::UnknownRole(hello.client_role))?;
    conn.send(ack, &[])?;
    Ok(PeerInfo {
        pid: hello.pid,
        role,
    })
}

/// 宿主监听 socket；析构时删除 socket 文件。
#[derive(Debug)]
pub struct HostListener {
    listener: UnixListener,
    path: PathBuf,
}

impl HostListener {
    /// 在 `path` 上监听；若残留上次会话的 socket 文件则先删除。
    ///
    /// 路径经环境变量 `UMESHU_HOST_SOCKET` 传给游戏进程。
    pub fn bind(path: &Path) -> io::Result<Self> {
        if let Ok(meta) = std::fs::symlink_metadata(path)
            && meta.file_type().is_socket()
        {
            std::fs::remove_file(path)?;
        }
        let listener = UnixListener::bind(path)?;
        Ok(Self {
            listener,
            path: path.to_path_buf(),
        })
    }

    /// socket 文件路径。
    #[must_use]
    pub fn path(&self) -> &Path {
        &self.path
    }

    /// 切换监听模式；非阻塞时若尚无连接，`accept` 返回 `WouldBlock`。
    pub fn set_nonblocking(&self, nonblocking: bool) -> io::Result<()> {
        self.listener.set_nonblocking(nonblocking)
    }

    /// 接受一个连接。
    pub fn accept(&self) -> io::Result<Connection> {
        let (stream, _) = self.listener.accept()?;
        Connection::new(stream)
    }
}

impl Drop for HostListener {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.path);
    }
}

#[cfg(target_vendor = "apple")]
fn disable_sigpipe(fd: BorrowedFd<'_>) -> io::Result<()> {
    let one: libc::c_int = 1;
    // SAFETY: fd 在调用期间有效；选项值指向栈上的 c_int，长度与之一致。
    let rc = unsafe {
        libc::setsockopt(
            fd.as_raw_fd(),
            libc::SOL_SOCKET,
            libc::SO_NOSIGPIPE,
            (&raw const one).cast(),
            mem::size_of::<libc::c_int>() as libc::socklen_t,
        )
    };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

/// Linux / Android 在每次发送时用 `MSG_NOSIGNAL`，无需设置 socket 选项。
#[cfg(not(target_vendor = "apple"))]
fn disable_sigpipe(_fd: BorrowedFd<'_>) -> io::Result<()> {
    Ok(())
}

/// 一次 `sendmsg`，返回实际发送的字节数；`fds` 非空时附带 `SCM_RIGHTS`。
fn send_with_fds(sock: BorrowedFd<'_>, bytes: &[u8], fds: &[BorrowedFd<'_>]) -> io::Result<usize> {
    let mut iov = libc::iovec {
        iov_base: bytes.as_ptr().cast_mut().cast(),
        iov_len: bytes.len(),
    };
    let mut control = CmsgBuffer([0u8; SEND_CMSG_CAPACITY]);
    // SAFETY: msghdr 是纯 C 结构体，全零是合法的“无地址、无控制数据”初始值。
    let mut msg: libc::msghdr = unsafe { mem::zeroed() };
    msg.msg_iov = &raw mut iov;
    msg.msg_iovlen = 1;

    if !fds.is_empty() {
        let data_len = mem::size_of_val(fds) as libc::c_uint;
        // SAFETY: CMSG_SPACE / CMSG_LEN 只做算术。
        let (space, len) = unsafe { (libc::CMSG_SPACE(data_len), libc::CMSG_LEN(data_len)) };
        if space as usize > SEND_CMSG_CAPACITY {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "附带 fd 过多"));
        }
        msg.msg_control = control.0.as_mut_ptr().cast();
        msg.msg_controllen = space as _;
        // SAFETY: msg_control 指向对齐且长度为 `space` 的缓冲，CMSG_FIRSTHDR 必然返回其起始处；
        // 写入的 fd 数据长度 `data_len` 不超过 `space - CMSG_LEN(0)`。
        unsafe {
            let cmsg = libc::CMSG_FIRSTHDR(&raw const msg);
            (*cmsg).cmsg_level = libc::SOL_SOCKET;
            (*cmsg).cmsg_type = libc::SCM_RIGHTS;
            (*cmsg).cmsg_len = len as _;
            let data = libc::CMSG_DATA(cmsg).cast::<RawFd>();
            for (i, fd) in fds.iter().enumerate() {
                data.add(i).write_unaligned(fd.as_raw_fd());
            }
        }
    }

    loop {
        // SAFETY: msg 中的 iov 与控制缓冲在调用期间有效，sock 是有效 fd。
        let n = unsafe { libc::sendmsg(sock.as_raw_fd(), &raw const msg, SEND_FLAGS) };
        if n >= 0 {
            return Ok(n as usize);
        }
        let err = io::Error::last_os_error();
        if err.kind() != io::ErrorKind::Interrupted {
            return Err(err);
        }
    }
}

/// 一次 `recvmsg`，把收到的 fd 追加到 `fds_out`，返回读到的字节数（0 表示 EOF）。
fn recv_with_fds(
    sock: BorrowedFd<'_>,
    out: &mut [u8],
    fds_out: &mut VecDeque<OwnedFd>,
) -> Result<usize, TransportError> {
    let mut iov = libc::iovec {
        iov_base: out.as_mut_ptr().cast(),
        iov_len: out.len(),
    };
    let mut control = CmsgBuffer([0u8; RECV_CMSG_CAPACITY]);
    // SAFETY: 同 send_with_fds，全零 msghdr 合法。
    let mut msg: libc::msghdr = unsafe { mem::zeroed() };
    msg.msg_iov = &raw mut iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.0.as_mut_ptr().cast();
    msg.msg_controllen = RECV_CMSG_CAPACITY as _;

    let n = loop {
        // SAFETY: iov 与控制缓冲在调用期间有效且可写，sock 是有效 fd。
        let n = unsafe { libc::recvmsg(sock.as_raw_fd(), &raw mut msg, RECV_FLAGS) };
        if n >= 0 {
            break n as usize;
        }
        let err = io::Error::last_os_error();
        if err.kind() != io::ErrorKind::Interrupted {
            return Err(err.into());
        }
    };

    let mut received = 0usize;
    // SAFETY: 内核已按 msg_controllen 填好控制缓冲；CMSG_FIRSTHDR / CMSG_NXTHDR
    // 只在该范围内遍历，越界时返回空指针。每个 SCM_RIGHTS 数据区内的 fd
    // 都是内核刚为本进程安装的新描述符，由我们独占，可以转成 OwnedFd。
    unsafe {
        let mut cmsg = libc::CMSG_FIRSTHDR(&raw const msg);
        while !cmsg.is_null() {
            if (*cmsg).cmsg_level == libc::SOL_SOCKET && (*cmsg).cmsg_type == libc::SCM_RIGHTS {
                let data_len =
                    ((*cmsg).cmsg_len as usize).saturating_sub(libc::CMSG_LEN(0) as usize);
                let data = libc::CMSG_DATA(cmsg).cast::<RawFd>();
                for i in 0..data_len / mem::size_of::<RawFd>() {
                    fds_out.push_back(OwnedFd::from_raw_fd(data.add(i).read_unaligned()));
                    received += 1;
                }
            }
            cmsg = libc::CMSG_NXTHDR(&raw const msg, cmsg);
        }
    }
    for fd in fds_out.iter().skip(fds_out.len() - received) {
        set_cloexec(fd.as_fd())?;
    }

    if msg.msg_flags & libc::MSG_CTRUNC != 0 || fds_out.len() > MAX_ATTACHED_FDS {
        let total = fds_out.len();
        fds_out.clear();
        return Err(TransportError::TooManyFds(total.max(received)));
    }
    Ok(n)
}

/// Linux / Android 已用 `MSG_CMSG_CLOEXEC` 原子设置。
#[cfg(any(target_os = "linux", target_os = "android"))]
fn set_cloexec(_fd: BorrowedFd<'_>) -> io::Result<()> {
    Ok(())
}

/// 其他平台没有 `MSG_CMSG_CLOEXEC`，收到后补设，避免 fd 泄漏进 exec 出的游戏进程。
#[cfg(not(any(target_os = "linux", target_os = "android")))]
fn set_cloexec(fd: BorrowedFd<'_>) -> io::Result<()> {
    // SAFETY: fd 有效，F_SETFD 只修改描述符标志。
    let rc = unsafe { libc::fcntl(fd.as_raw_fd(), libc::F_SETFD, libc::FD_CLOEXEC) };
    if rc == -1 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs::File;
    use std::io::{Read, Write};
    use umeshu_protocol::{
        BufferRegisterPayload, LifecycleCmdPayload, LifecycleCommand, PROTOCOL_VERSION, WirePod,
    };

    fn pair() -> (Connection, Connection) {
        let (a, b) = UnixStream::pair().expect("socketpair");
        (
            Connection::new(a).expect("wrap"),
            Connection::new(b).expect("wrap"),
        )
    }

    fn pipe() -> (File, File) {
        let mut fds = [0 as RawFd; 2];
        // SAFETY: fds 指向两个可写的 c_int。
        let rc = unsafe { libc::pipe(fds.as_mut_ptr()) };
        assert_eq!(rc, 0);
        // SAFETY: pipe 成功后两个 fd 归我们独占。
        unsafe { (File::from_raw_fd(fds[0]), File::from_raw_fd(fds[1])) }
    }

    #[test]
    fn passes_real_fd_with_message() {
        let (mut host, mut game) = pair();
        let (mut reader, writer) = pipe();
        let reg = BufferRegisterPayload {
            window_id: 0x1001,
            slot_index: 1,
            generation: 3,
            width: 1280,
            height: 720,
            stride_pixels: 1280,
            ahb_format: 1,
        };
        game.send(&reg, &[writer.as_fd()]).expect("send");
        drop(writer);

        let msg = host.recv().expect("recv");
        assert_eq!(msg.kind, MessageKind::BufferRegister);
        assert_eq!(msg.payload::<BufferRegisterPayload>(), Ok(reg));
        assert_eq!(msg.fds.len(), 1);

        // 通过收到的 fd 写入，原 pipe 读端能读到，证明是同一个打开的文件。
        let mut received = File::from(msg.fds.into_iter().next().expect("one fd"));
        received.write_all(b"ahb").expect("write");
        drop(received);
        let mut text = String::new();
        reader.read_to_string(&mut text).expect("read");
        assert_eq!(text, "ahb");
    }

    #[test]
    fn handshake_validates_role_and_acks() {
        let (mut host, mut game) = pair();
        let ack = HandshakeAckPayload {
            display_width: 2400,
            display_height: 1080,
            max_refresh_mhz: 120_000,
            feature_flags: 0b11,
        };
        let hello = HandshakePayload {
            pid: 4242,
            client_role: ClientRole::VulkanWsi as u32,
        };
        game.send(&hello, &[]).expect("send");
        let peer = accept_handshake(&mut host, &ack).expect("handshake");
        assert_eq!(
            peer,
            PeerInfo {
                pid: 4242,
                role: ClientRole::VulkanWsi
            }
        );
        let reply = game.recv().expect("ack");
        assert_eq!(reply.payload::<HandshakeAckPayload>(), Ok(ack));

        // 未知角色被拒绝
        game.send(
            &HandshakePayload {
                pid: 1,
                client_role: 99,
            },
            &[],
        )
        .expect("send");
        assert!(matches!(
            accept_handshake(&mut host, &ack),
            Err(TransportError::UnknownRole(99))
        ));
    }

    #[test]
    fn rejects_version_mismatch_and_reports_close() {
        let (mut host, game) = pair();
        let cmd = LifecycleCmdPayload {
            command: LifecycleCommand::ResumeForeground as u32,
            epoch: 1,
        };
        let mut header = PacketHeader::new(MessageKind::LifecycleCmd, 8, 0);
        header.version = PROTOCOL_VERSION + 1;
        let mut raw = Vec::new();
        raw.extend_from_slice(header.as_wire_bytes());
        raw.extend_from_slice(cmd.as_wire_bytes());
        (&game.stream).write_all(&raw).expect("write");
        assert!(matches!(
            host.recv(),
            Err(TransportError::Protocol(
                ProtocolError::VersionMismatch { .. }
            ))
        ));
    }

    #[test]
    fn timed_read_resumes_partial_header_and_payload_with_fd() {
        let (mut host, game) = pair();
        host.set_read_timeout(Some(std::time::Duration::from_millis(20)))
            .unwrap();
        let (_, writer) = pipe();
        let payload = BufferRegisterPayload {
            window_id: 1,
            slot_index: 0,
            generation: 1,
            width: 4,
            height: 4,
            stride_pixels: 4,
            ahb_format: 1,
        };
        let mut buf = [0; MAX_MESSAGE_SIZE];
        let n = encode_message(&payload, 1, &mut buf).unwrap();
        assert_eq!(
            send_with_fds(game.socket(), &buf[..4], &[writer.as_fd()]).unwrap(),
            4
        );
        for part in [
            &buf[4..PacketHeader::SIZE + 1],
            &buf[PacketHeader::SIZE + 1..n],
        ] {
            assert!(
                matches!(host.recv(), Err(TransportError::Io(e)) if matches!(e.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut))
            );
            (&game.stream).write_all(part).unwrap();
        }
        let received = host.recv().unwrap();
        assert_eq!(received.payload(), Ok(payload));
        assert_eq!(received.fds.len(), 1);
    }

    #[test]
    fn reports_peer_closed_at_message_boundary() {
        let (mut host, game) = pair();
        drop(game);
        assert!(matches!(host.recv(), Err(TransportError::PeerClosed)));
    }

    #[test]
    fn listener_accepts_and_cleans_up_socket_file() {
        let path = std::env::temp_dir().join(format!("umeshu-host-{}.sock", std::process::id()));
        let listener = HostListener::bind(&path).expect("bind");
        let client = UnixStream::connect(&path).expect("connect");
        let mut game = Connection::new(client).expect("wrap");
        let mut host = listener.accept().expect("accept");
        let cmd = LifecycleCmdPayload {
            command: LifecycleCommand::PrepareBackground as u32,
            epoch: 2,
        };
        host.send(&cmd, &[]).expect("send");
        assert_eq!(game.recv().expect("recv").payload(), Ok(cmd));
        drop(listener);
        assert!(!path.exists());
    }
}
