# 附录：TinyWebServer 完整工作流程（逐细节版）

---

## 综述

整个服务器分 **4 个层次**：

```
┌─────────────────────────────────────────────────────────┐
│  Layer 4: 功能层                                         │
│  HttpRequest (解析请求)  +  HttpResponse (生成响应)       │
├─────────────────────────────────────────────────────────┤
│  Layer 3: 连接层                                         │
│  HttpConn (单连接管理: read → process → write)           │
├─────────────────────────────────────────────────────────┤
│  Layer 2: 基础设施层                                      │
│  Buffer (读写缓冲) + ThreadPool (线程池)                   │
│  + HeapTimer (定时器) + SqlConnPool (数据库连接池)         │
├─────────────────────────────────────────────────────────┤
│  Layer 1: 系统抽象层                                      │
│  Epoller (epoll 封装) + Log (日志系统)                    │
└─────────────────────────────────────────────────────────┘
```

---

## 阶段一：启动（main 函数）

### 1.1 参数解析

```cpp
int main(int argc, char* argv[]) {
    int port        = atoi(argv[1]);  // 监听端口，如 8080
    int trigMode    = atoi(argv[2]);  // 触发模式 0/1/2/3
    int timeoutMS   = atoi(argv[3]);  // 连接超时时间（毫秒）
    bool openLog    = atoi(argv[4]);  // 是否开启日志
    int threadNum   = atoi(argv[5]);  // 线程池线程数
    int sqlPort     = atoi(argv[6]);  // MySQL端口，如 3306
    char* sqlUser   = argv[7];        // 数据库用户名
    char* sqlPwd    = argv[8];        // 数据库密码
    char* dbName    = argv[9];        // 数据库名
    int connPoolNum = atoi(argv[10]); // 数据库连接池大小
    int logLevel    = atoi(argv[11]); // 日志等级 0/1/2/3
    int logQueSize  = atoi(argv[12]); // 日志阻塞队列大小
```

### 1.2 逐模块初始化

```
1. Log::Instance()->init(logLevel, "./log", ".log", logQueSize)
   ├── 创建日志目录 ./log
   ├── 打开第一个日志文件: ./log/YYYY_MM_DD.log
   ├── 如果 logQueSize > 0: 开启异步模式
   │   ├── new BlockQueue<std::string>(logQueSize)
   │   └── new std::thread(FlushLogThread) → detach 后台运行
   └── isOpen_ = true

2. SqlConnPool::Instance()->Init(sqlHost, sqlPort, sqlUser, sqlPwd, dbName, connPoolNum)
   ├── for (i = 0; i < connPoolNum; i++):
   │   ├── mysql_init()       → 分配 MYSQL 对象
   │   ├── mysql_real_connect() → TCP三次握手 + MySQL认证握手
   │   └── connQue_.push(conn)  → 放入空闲队列
   └── sem_init(&semId_, 0, connPoolNum)  → 信号量设为连接池大小

3. WebServer 构造函数
   ├── InitSocket_()           → 创建 listen socket + 绑定 + 监听
   ├── InitEventMode_(trigMode) → 设置 LT/ET 模式
   ├── new HeapTimer()          → 创建定时器
   ├── new ThreadPool(threadNum) → 创建线程池（线程立即启动、detach）
   └── new Epoller(1024)        → 创建 epoll 实例
```

### 1.3 InitSocket_ —— 创建监听 socket

```
socket(AF_INET, SOCK_STREAM, 0)
  → 返回 listenFd_

设置 SO_LINGER 选项（优雅关闭）

SetFdNonblock(listenFd_)
  → fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK)
  → 核心: accept() 不会阻塞 — 如果没有新连接，立刻返回 -1 (EAGAIN)

创建 sockaddr_in:
  sin_family = AF_INET          (IPv4)
  sin_addr   = INADDR_ANY       (监听所有网卡 0.0.0.0)
  sin_port   = htons(port_)     (主机字节序 → 网络字节序)

bind(listenFd_, addr, sizeof(addr))
  → 把 socket 绑定到 0.0.0.0:port

listen(listenFd_, 6)
  → 内核维护两个队列: SYN队列(半连接) + ACCEPT队列(已完成连接)
  → backlog=6, ACCEPT队列最多存 6 个已完成三次握手的连接

epoller_->AddFd(listenFd_, EPOLLIN | listenEvent_)
  → epoll_ctl(epollFd_, EPOLL_CTL_ADD, listenFd_, {events, {fd=listenFd_}})
  → listenEvent_ 根据 trigMode 可能是:
      - EPOLLIN | EPOLLET     (listenFd 边沿触发)
      - EPOLLIN               (listenFd 电平触发)
```

---

## 阶段二：事件循环（Start 方法）

```
WebServer::Start() {

    while (!isClose_) {

        ═══════════ ① 等待事件 ═══════════

        int eventCnt = epoller_->Wait(timeoutMS_);
        //   → epoll_wait(epollFd_, events_.data(), events_.size(), timeoutMS_)
        //   → timeoutMS_ = -1:  一直阻塞，直到有事件
        //   → timeoutMS_ = N:   等待 N 毫秒，超时返回 0

        ═══════════ ② 遍历就绪事件 ═══════════

        for (int i = 0; i < eventCnt; i++) {
            int fd      = epoller_->GetEventFd(i);    // 哪个 fd 有事件
            uint32_t ev = epoller_->GetEvents(i);     // 什么事件

            ┌─────────────────────────────────────────────┐
            │  分支1: fd == listenFd_  →  新连接来了！       │
            │  分支2: ev & EPOLLIN     →  客户端发数据来了！  │
            │  分支3: ev & EPOLLOUT    →  可以去发送响应了！  │
            │  分支4: ev & (EPOLLRDHUP | EPOLLHUP | EPOLLERR) → 连接异常，关闭 │
            └─────────────────────────────────────────────┘
        }
    }
}
```

---

## 阶段三：新连接建立（DealListen_）

```
触发: listenFd_ 变为可读（有新连接）

WebServer::DealListen_() {

    while (true) {  // ET 模式下必须循环 accept
        ═══════════ ① accept 新连接 ═══════════

        sockaddr_in addr;
        socklen_t len = sizeof(addr);
        int fd = accept(listenFd_, (sockaddr*)&addr, &len);
        //   返回新的 connFd


        ═══════════ ② 判断是否达到上限 ═══════════

        if (fd >= MAX_FD) {  // MAX_FD = 65536
            close(fd);
            return;
        }


        ═══════════ ③ 加入管理 ═══════════

        AddClient_(fd, addr);


        ═══════════ ④ ET 模式的处理 ═══════════

        if (errno == EAGAIN) break;
        //   非阻塞 socket + ET 模式:
        //   读完所有就绪连接 → accept 返回 -1 + errno=EAGAIN → 退出循环
    }
}
```

### AddClient_ —— 把一个新连接注册到整个系统

```
WebServer::AddClient_(int fd, sockaddr_in addr) {

    ═══════════ ① 初始化 HttpConn ═══════════

    users_[fd].init(fd, addr);
    //   将 HttpConn 对象存入 users_ map (fd → HttpConn)
    //   内部: fd_=fd, addr_=addr, isClose_=false
    //        readBuff_.RetrieveAll()  清空读缓冲
    //        writeBuff_.RetrieveAll() 清空写缓冲


    ═══════════ ② 注册定时器 ═══════════

    timer_->add(fd, timeoutMS_,
        std::bind(&WebServer::CloseConn_, this, &users_[fd])
    );
    //   超时时间 = 当前时间 + timeoutMS_ 毫秒
    //   超时回调 = CloseConn_(&users_[fd])
    //
    //   内部流程:
    //     if (ref_.count(fd)):
    //       已存在 → 更新 expires + cb → siftdown 或 siftup 调整堆
    //     else:
    //       新节点 → heap_.push_back({fd, expires, cb})
    //              → ref_[fd] = heap_.size()-1
    //              → siftup(新节点下标)


    ═══════════ ③ 注册 epoll 事件 ═══════════

    epoller_->AddFd(fd, EPOLLIN | connEvent_);
    //   → epoll_ctl(epollFd_, EPOLL_CTL_ADD, fd, {EPOLLIN | connEvent_, {fd=fd}})
    //
    //   connEvent_ 根据 trigMode:
    //     EPOLLET | EPOLLONESHOT   (ET + ONESHOT 模式)
    //     EPOLLONESHOT             (LT + ONESHOT 模式)
    //     0                        (纯 LT 模式)
    //
    //   EPOLLONESHOT 作用: 这个 fd 上的事件处理完后自动摘除
    //     (epoll 不再通知这个 fd 的事件，直到你重新 ModFd 注册)


    ═══════════ ④ 设置非阻塞 ═══════════

    SetFdNonblock(fd);
}
```

---

## 阶段四：读数据（DealRead_ → OnRead_）

```
触发: connFd 变为可读（客户端发来了 HTTP 请求）

WebServer::DealRead_(HttpConn* client) {

    ═══════════ ① 续命 ═══════════

    ExtentTime_(client);
    //   → timer_->adjust(client->GetFd(), timeoutMS_);
    //   客户端活跃 → 延长超时时间
    //   内部: heap_[ref_[fd]].expires = Clock::now() + MS(timeoutMS_)
    //        → siftdown() 调整堆


    ═══════════ ② 提交线程池 ═══════════

    threadpool_->AddTask(
        std::bind(&WebServer::OnRead_, this, client)
    );
    //   OnRead_ 被包装成 std::function<void()>
    //   丢进线程池的任务队列 → 唤醒一个工作线程去执行
}
```

### OnRead_ —— 真正执行读操作（在线程池的工作线程中执行）

```
WebServer::OnRead_(HttpConn* client) {

    ═══════════ ① 读数据 ═══════════

    int readErrno = 0;
    ssize_t len = client->read(&readErrno);
    //   → HttpConn::read()
    //     → readBuff_.ReadFd(fd_, &readErrno)
    //       ↓
    //       见下方 "HttpConn::read 详细流程"


    ═══════════ ② 根据读取结果分派 ═══════════

    if (len > 0) {
        OnProcess(client);    // 读到了数据 → 处理 HTTP 请求
    } else {
        CloseConn_(client);   // len<=0 → 对方关连接 或 读出错
    }
}
```

### HttpConn::read —— Buffer::ReadFd 详解

```
ssize_t HttpConn::read(int* saveErrno) {

    return readBuff_.ReadFd(fd_, saveErrno);
    //       ↓ 进入 Buffer::


    ═══════════ ① 准备 iovec ═══════════

    char extrabuf[65536];       // 栈上临时空间，64KB
    struct iovec iov[2];

    iov[0].iov_base = BeginWrite();
    //    = buffer_.data() + writePos_
    iov[0].iov_len  = WritableBytes();
    //    = buffer_.size() - writePos_

    iov[1].iov_base = extrabuf;
    iov[1].iov_len  = sizeof(extrabuf);  // 65536

    const int iovcnt = (WritableBytes() < sizeof(extrabuf)) ? 2 : 1;
    //   如果 buffer_ 剩余空间 >= 64KB: 只用 iov[0]，一个就够了
    //   如果 buffer_ 剩余空间 <  64KB: 用 iov[0] + iov[1]，溢出部分写到 extrabuf


    ═══════════ ② 一次系统调用 readv ═══════════

    ssize_t len = readv(fd_, iov, iovcnt);
    //   内核: 先把数据填满 iov[0] (buffer_剩余空间)
    //        再把溢出数据写入 iov[1] (extrabuf)
    //
    //   一次系统调用 = 一次用户态↔内核态切换
    //   (如果用两次 read，就是两次切换)


    ═══════════ ③ 更新指针 ═══════════

    if (len <= WritableBytes()) {
        writePos_ += len;
        //   全部数据落在 buffer_ 里，writePos_ 前进即可
    } else {
        writePos_ = buffer_.size();
        //   buffer_ 写满了，溢出数据在 extrabuf 里
        Append(extrabuf, len - WritableBytes());
        //   把溢出数据追加到 buffer_ 末尾（触发 MakeSpace_ → 可能整理或扩容）
    }

    return len;
}
```

### MakeSpace_ —— 空间不够时自动处理

```
Append → EnsureWriteable(len) → WritableBytes() < len → MakeSpace_(len)


void Buffer::MakeSpace_(size_t len) {

    ═══════════ 策略A: 整理（优先） ═══════════

    if (WritableBytes() + PrependableBytes() >= len) {
        //   把未读数据前移到 buffer_ 开头，回收已读空间

        size_t readable = ReadableBytes();
        std::copy(BeginPtr_() + readPos_,    // 源: 未读数据起始
                  BeginPtr_() + writePos_,   // 源: 未读数据末尾
                  BeginPtr_());               // 目标: buffer_ 开头

        readPos_  = 0;
        writePos_ = readable;
        //   此时 WritableBytes = buffer_.size() - readable

        //   示例:
        //   整理前: [aaaaaaaaaaa][BBBBBBBBBB][    空闲200     ]
        //           readPos_=11  writePos_=22
        //   整理后: [BBBBBBBBBB][              空闲               ]
        //           readPos_=0   writePos_=11, 空闲多了11字节
    }


    ═══════════ 策略B: 扩容（策略A不够时才用） ═══════════

    if (WritableBytes() < len) {
        buffer_.resize(writePos_ + len + 1);
        //   vector 自动分配更大内存块，拷贝旧数据过去
        //   +1 是为了留一点缓冲
    }
}
```

---

## 阶段五：处理 HTTP 请求（OnProcess → HttpConn::process）

```
WebServer::OnProcess(HttpConn* client) {

    ═══════════ ① 解析 + 生成响应 ═══════════

    if (client->process()) {
        //  ↓ 进入 HttpConn::process()


        ═══════════ 成功 → 注册写事件 ═══════════

        epoller_->ModFd(client->GetFd(), connEvent_ | EPOLLOUT);
        //   → epoll_ctl(epollFd_, EPOLL_CTL_MOD, fd,
        //               {EPOLLOUT | connEvent_, {fd=fd}})
        //
        //   ET+ONESHOT 模式下 connEvent_ = EPOLLET | EPOLLONESHOT
        //   实际注册: EPOLLOUT | EPOLLET | EPOLLONESHOT
        //
        //   因为 EPOLLONESHOT，之前注册的 EPOLLIN 被自动摘除了
        //   现在重新注册 EPOLLOUT，等待 socket 可写
    } else {

        ═══════════ 数据不够 → 继续读 ═══════════

        epoller_->ModFd(client->GetFd(), connEvent_ | EPOLLIN);
        //   请求还没接收完整，继续等待数据到达
    }
}
```

### HttpConn::process —— 解析请求 + 生成响应

```
bool HttpConn::process() {

    ═══════════ ① HttpRequest::parse() —— 解析 HTTP 请求 ═══════════

    if (request_.parse(readBuff_)) {
        //   状态机逐行解析 readBuff_ 中的数据
        //   成功 → state_ = FINISH


        ═══════════ ② HttpResponse::MakeResponse() —— 生成响应 ═══════════

        response_.Init(srcDir, request_.path(), request_.IsKeepAlive(), 200);

        response_.MakeResponse(writeBuff_);
        //   ↓ 四步生成响应


        ═══════════ ③ 准备 iovec 分散写 ═══════════

        iov_[0].iov_base = (void*)writeBuff_.Peek();
        iov_[0].iov_len  = writeBuff_.ReadableBytes();
        //   iov[0]: 响应行 + 响应头 → 在 writeBuff_ 缓冲区里

        iov_[1].iov_base = response_.File();
        iov_[1].iov_len  = response_.FileLen();
        //   iov[1]: 文件内容 → mmap 映射的内存（零拷贝！）

        iovCnt_ = 2;
        return true;
    }

    return false;
}
```

### HttpResponse::MakeResponse —— 四步生成响应

```
void HttpResponse::MakeResponse(Buffer& buff) {

    ═══════════ ① 判断文件状态 ═══════════

    if (stat((srcDir_ + path_).data(), &mmFileStat_) < 0) {
        code_ = 404;                       // 文件不存在
    } else if (mmFileStat_.st_mode & S_IFDIR) {
        code_ = 400;                       // 请求的是目录
    } else if (!(mmFileStat_.st_mode & S_IROTH)) {
        code_ = 403;                       // 无读权限
    } else {
        code_ = 200;                       // 一切正常
    }


    ═══════════ ② ErrorHtml —— 如果出错，生成错误页面 ═══════════

    if (code_ != 200) {
        //   拼一个简单的 HTML 错误页面:
        //   <html><body>404 Not Found</body></html>
    }


    ═══════════ ③ AddStateLine_ —— 状态行 ═══════════

    buff.Append("HTTP/1.1 " + std::to_string(code_) + " " + STATUS[code_] + "\r\n");
    //   → "HTTP/1.1 200 OK\r\n"
    //   → "HTTP/1.1 404 Not Found\r\n"


    ═══════════ ④ AddHeader_ —— 响应头 ═══════════

    buff.Append("Connection: ");
    buff.Append(isKeepAlive_ ? "keep-alive\r\n" : "close\r\n");

    buff.Append("Content-Type: " + GetFileType_() + "\r\n");
    //   .html → text/html
    //   .jpg  → image/jpeg
    //   .png  → image/png
    //   其他  → text/plain


    ═══════════ ⑤ AddContent_ —— 响应体 ═══════════

    int srcFd = open((srcDir_ + path_).data(), O_RDONLY);
    //   打开请求的文件

    mmFile_ = (char*)mmap(0, mmFileStat_.st_size,
                           PROT_READ, MAP_PRIVATE, srcFd, 0);
    //   把文件映射到内存:
    //   磁盘 → 内核页缓存 ← mmap 让用户态直接访问
    //   不需要 copy 到用户态缓冲区，省一次拷贝

    close(srcFd);
    //   映射建立后就可以关闭文件描述符了

    buff.Append("Content-Length: " + std::to_string(mmFileStat_.st_size) + "\r\n\r\n");
    //   注意最后的 \r\n\r\n — 头部和体之间的空行
    //   文件内容本身不在 buff 里，而是通过 mmFile_ 直接发送


    ═══════════ 关键设计: 为什么文件内容不在 buffer 里？ ═══════════

    //  writeBuff_ (iov[0]) : 响应行 + 响应头 → 在用户态缓冲区
    //  mmFile_  (iov[1]) : 文件内容       → mmap 映射内核页缓存
    //
    //  发送时用 writev(fd, iov, 2) 一次系统调用全部发出
    //  文件内容没有从内核拷到用户态 → 零拷贝
}
```

### HttpRequest::parse —— 状态机解析细节

```
bool HttpRequest::parse(Buffer& buff) {

    const char* lineEnd   = nullptr;
    const char* lineBegin = buff.Peek();


    ═══════════ while 循环: 逐行找 \r\n ═══════════

    while ((lineEnd = strstr(lineBegin, "\r\n")) != nullptr) {

        //   ① 切出这一行
        std::string line(lineBegin, lineEnd - lineBegin);

        //   ② 根据状态分发
        switch (state_) {

        case REQUEST_LINE:
            ┌─────────────────────────────────────────┐
            │ ParseRequestLine_(line)                  │
            │   regex: ^([^ ]*) ([^ ]*) HTTP/([^ ]*)$ │
            │   → method_  = match[1]  (GET/POST)     │
            │   → path_    = match[2]  (/index.html)  │
            │   → version_ = match[3]  (1.1)          │
            │   → ParsePath_()                         │
            │       if (path_=="/") path_="/index.html"│
            └─────────────────────────────────────────┘
            state_ = HEADERS;
            break;

        case HEADERS:
            if (line.empty()) {
                //   空行 → 头部结束了！
                if (POST && Content-Length)
                    state_ = BODY;    // 还有请求体要读
                else
                    state_ = FINISH;  // GET 请求，完成！
            } else {
                ┌─────────────────────────────────────────┐
                │ ParseHeader_(line)                       │
                │   regex: ^([^:]*): ?(.*)$               │
                │   → header_[match[1]] = match[2]         │
                │   "Host: localhost:8080"                  │
                │   → header_["Host"] = "localhost:8080"   │
                └─────────────────────────────────────────┘
            }
            break;

        case BODY:
            ┌─────────────────────────────────────────┐
            │ ParseBody_(line)                         │
            │   → body_ = line                         │
            │   → ParsePost_()                         │
            │       if (POST && Content-Type ==         │
            │           "application/x-www-form-urlencoded")
            │           → ParseFromUrlencoded_()        │
            │             ① 按 & 拆分键值对             │
            │             ② 按 = 拆分 key 和 value      │
            │             ③ URL 解码 (%20 → 空格 等)   │
            │             ④ post_[key] = value          │
            │   → UserVerify(name, pwd, isLogin)       │
            │       → SqlConnRAII 借连接               │
            │       → mysql_query 查数据库             │
            │       → 登录: 验证密码                   │
            │       → 注册: INSERT 新用户              │
            └─────────────────────────────────────────┘
            state_ = FINISH;
            break;

        case FINISH:
            break;
        }


        //   ③ 消费这一行（读指针前进）
        buff.Retrieve(lineEnd - lineBegin + 2);
        //   +2 是因为 \r\n 占两个字节也要消费掉
        lineBegin = buff.Peek();
    }


    ═══════════ 判断是否解析完成 ═══════════

    return state_ == FINISH;
    //   true:  解析完成！下一步生成响应
    //   false: 数据不够（\r\n 还没到），等下次 epoll 通知继续读
}
```

---

## 阶段六：发送响应（DealWrite_ → OnWrite_）

```
触发: connFd 变为可写（客户端准备好接收数据）

WebServer::DealWrite_(HttpConn* client) {

    ═══════════ ① 续命 ═══════════

    ExtentTime_(client);


    ═══════════ ② 提交线程池 ═══════════

    threadpool_->AddTask(
        std::bind(&WebServer::OnWrite_, this, client)
    );
}
```

### OnWrite_ —— 执行写操作

```
WebServer::OnWrite_(HttpConn* client) {

    ═══════════ ① 发送数据 ═══════════

    int writeErrno = 0;
    ssize_t len = client->write(&writeErrno);
    //   → HttpConn::write()


    ═══════════ ② 判断是否发完 ═══════════

    if (client->ToWriteBytes() == 0) {
        //   全部发完了！

        if (client->IsKeepAlive()) {
            //   长连接 → 重置状态，继续等待下一个请求
            OnProcess(client);
            //   内部: client->process() → 但不立即处理
            //   实际上是重新注册 EPOLLIN，等下一个请求
        } else {
            //   短连接 → 关闭
            CloseConn_(client);
        }
    } else {
        //   还没发完 → 继续注册 EPOLLOUT，等待下一次可写
        epoller_->ModFd(client->GetFd(), connEvent_ | EPOLLOUT);
    }
}
```

### HttpConn::write —— writev 分散写

```
ssize_t HttpConn::write(int* saveErrno) {

    ssize_t len = writev(fd_, iov_, iovCnt_);
    //   iov_[0]: writeBuff_ 中的数据（响应行+响应头）
    //   iov_[1]: mmFile_ 映射的文件内容
    //
    //   内核: 把 iov[0] 和 iov[1] 的数据依次发送到 socket
    //   一次 writev = 一次系统调用


    ═══════════ 更新 iovec（处理部分发送） ═══════════

    if (len > 0) {
        //   更新每个 iov 的指针和长度
        //   如果 iov[0].iov_len 这次全发完了 → 继续发 iov[1]
        //   如果 iov[1] 也全发完了 → ToWriteBytes() == 0
        //
        //   TCP 发送缓冲区可能满了，所以可能只发出去一部分
        //   更新 iov_ 后，下次 OnWrite_ 触发时继续发送剩余部分
    }

    return len;
    //   返回值: 本次实际发送的字节数
}
```

---

## 阶段七：连接关闭（CloseConn_）

```
触发:
  - OnRead_: read 返回 <= 0 (客户端关闭 / 读错误)
  - OnWrite_: 短连接发送完毕
  - 定时器: 连接超时
  - DealRead_/DealWrite_: EPOLLHUP / EPOLLERR


WebServer::CloseConn_(HttpConn* client) {

    ═══════════ ① 从 epoll 移除 ═══════════

    epoller_->DelFd(client->GetFd());
    //   → epoll_ctl(epollFd_, EPOLL_CTL_DEL, fd, nullptr)


    ═══════════ ② 关闭 socket ═══════════

    client->Close();
    //   → close(fd_)
    //   → readBuff_.RetrieveAll()  清空读缓冲
    //   → writeBuff_.RetrieveAll() 清空写缓冲


    ═══════════ ③ 从定时器移除 ═══════════

    timer_->doWork(client->GetFd());
    //   → 从堆中删除该连接的计时器节点
}
```

---

## 阶段八：定时器滴答（HeapTimer::tick）

```
定时器在 epoll_wait 返回后、处理事件前被调用:

WebServer::Start() {
    while (!isClose_) {
        int eventCnt = epoller_->Wait(timeoutMS_);

        // ← 处理事件前，先处理超时连接
        timer_->tick();

        for (int i = 0; i < eventCnt; i++) { ... }
    }
}


HeapTimer::tick() {

    ═══════════ ① 获取当前时间 ═══════════

    auto now = Clock::now();


    ═══════════ ② 看堆顶 ═══════════

    while (!heap_.empty()) {
        TimerNode& node = heap_.front();

        if (std::chrono::duration_cast<MS>(node.expires - now).count() > 0) {
            break;
            //   堆顶还没过期 → 后面的都不检查
            //   (小根堆性质: 堆顶是最小值，它都没过期，后面的肯定也没过期)
        }

        ═══════════ ③ 过期了 → 触发回调 ═══════════

        node.cb();
        //   → CloseConn_(&users_[fd])
        //   关闭连接（完整流程见阶段七）

        pop();
        //   ① SwapNode(0, heap_.size()-1) — 堆顶和最后元素交换
        //   ② heap_.pop_back()             — 把原堆顶删掉
        //   ③ ref_.erase(id)              — 从映射表移除
        //   ④ siftdown_(0)                 — 新堆顶下沉到正确位置
    }
}
```

### 续命机制（adjust）

```
每次连接有数据活动时 → ExtentTime_ → timer_->adjust(fd, timeoutMS_)

void HeapTimer::adjust(int id, int newExpires) {
    size_t i = ref_[id];
    heap_[i].expires = Clock::now() + MS(newExpires);
    //   超时时间被推迟了 → 这个节点的值变大了 → 在小根堆里可能要下沉
    siftdown_(i, heap_.size());
}

活跃连接: 每次收到数据就续命，永远不会触发超时
僵尸连接: 一直不动 → 超时时间到达 → tick 发现堆顶过期 → 关闭
```

---

## 阶段九：日志系统运作

### 同步模式（logQueSize = 0 时）

```
调用 LOG_INFO("服务器启动，端口 %d", 8080)
  → 宏展开:
    do {
        Log* log = Log::Instance();
        if (log->IsOpen() && log->GetLevel() <= 1) {
            log->write(1, "服务器启动，端口 %d", 8080);
            //  ↓
            //  ① va_list 处理可变参数 → vsnprintf 格式化
            //  ② 拼日志行: [2026-06-04 14:30:00][INFO] 服务器启动，端口 8080
            //  ③ AppendLogLevelTitle_ 写入 buff_
            log->flush();
            //  ↓
            //  ① fputs(buff_.Peek(), fp_)  — 直接写到日志文件
            //  ② check 文件大小: 超过 MAX_LINES 行 → 创建新文件
            //  ③ check 日期: 新的一天 → 创建新文件
        }
    } while(0);
```

### 异步模式（logQueSize > 0 时）

```
启动时: writeThread_ = new std::thread(FlushLogThread) → detach

FlushLogThread() {
    while (true) {
        std::string msg = deque_->pop();
        //   → 从阻塞队列取一条日志（队列空则阻塞等待）
        fputs(msg.data(), fp_);
        //   → 写到磁盘
    }
}


调用 LOG_INFO(...):
  write() → 格式化日志 → deque_->push(formattedLog)
  flush() → 什么也不做 (异步模式下 flush 是空操作)

效果:
  - 业务线程: write() 把日志丢进队列 → 立刻返回（很快）
  - 后台线程: 不断从队列取日志 → fputs 写磁盘（慢操作在后台）
  - 业务线程不阻塞在磁盘 IO 上
```

---

## 阶段十：数据库连接池运作

```
初始化:
  SqlConnPool::Instance()->Init(host, port, user, pwd, db, poolSize)
    → 提前创建 poolSize 个 MySQL 连接
    → sem_init(&semId_, 0, poolSize)  ← 信号量初始值 = 连接池大小


HTTP 请求处理到 POST 登录/注册时:
  UserVerify(name, pwd, isLogin) {

      MYSQL* sql;
      SqlConnRAII raii(&sql, SqlConnPool::Instance());
      //  构造:
      //    *sql = GetConn()
      //           → sem_wait(&semId_)    // 信号量-1，没空闲就阻塞
      //           → lock_guard(mtx_)
      //           → conn = connQue_.front()
      //           → connQue_.pop()
      //           → return conn
      //
      //  现在 sql 指向一个可用的数据库连接

      mysql_query(sql, "SELECT ...");
      MYSQL_RES* res = mysql_store_result(sql);
      MYSQL_ROW row = mysql_fetch_row(res);
      // ... 验证密码 / 插入新用户

  }  // raii 析构:
      //   SqlConnRAII::~SqlConnRAII()
      //     → connpool_->FreeConn(sql_)
      //        → lock_guard(mtx_)
      //        → connQue_.push(conn)
      //        → sem_post(&semId_)    // 信号量+1，唤醒等待者
```

---

## 线程模型全景

```
╔═══════════════════════════════════════════════════════════════╗
║                        线程全景图                              ║
╠═══════════════════════════════════════════════════════════════╣
║                                                               ║
║  主线程 (WebServer::Start):                                   ║
║    while(!isClose_) {                                         ║
║      epoll_wait()  ← 阻塞等待事件                              ║
║      timer_.tick()  ← 处理超时                                 ║
║      for each event:                                          ║
║        DealListen_()  ← 新连接 (accept)                       ║
║        DealRead_()    ← 丢进线程池                            ║
║        DealWrite_()   ← 丢进线程池                            ║
║    }                                                          ║
║                                                               ║
║  工作线程 × N (ThreadPool):                                    ║
║    while(true) {                                              ║
║      cond_.wait(locker)  ← 等待任务                           ║
║      task = queue.front() ← 取出任务                          ║
║      unlock()             ← 执行前解锁                         ║
║      task()               ← OnRead_ / OnWrite_ / OnProcess    ║
║      lock()               ← 执行后重新上锁                     ║
║    }                                                          ║
║                                                               ║
║  日志线程 × 1 (异步模式):                                       ║
║    while(true) {                                              ║
║      msg = deque_.pop()  ← 从阻塞队列取                       ║
║      fputs(msg, fp_)     ← 写磁盘                             ║
║    }                                                          ║
║                                                               ║
║  EPOLLONESHOT 保证: 一个 fd 的同时只有一个线程在处理它           ║
║  ET 模式保证: 数据到达只通知一次，必须循环读完                      ║
║                                                               ║
╚═══════════════════════════════════════════════════════════════╝
```

---

## 一个请求的完整时间线

```
时间轴 →

T0: 用户在浏览器输入 http://localhost:8080/index.html

T1: 浏览器 → DNS 解析 localhost = 127.0.0.1
    → TCP三次握手 (SYN → SYN-ACK → ACK)
    → 内核 ACCEPT 队列中多了一个连接

T2: epoll_wait 返回，listenFd_ 可读

T3: 主线程 DealListen_()
    → accept() → 得到 connFd = 42
    → users_[42].init(42, addr)
    → timer_->add(42, 60000, CloseConn_)  ← 60秒超时
    → epoller_->AddFd(42, EPOLLIN | EPOLLET | EPOLLONESHOT)

T4: 浏览器发送 HTTP 请求:
    "GET /index.html HTTP/1.1\r\nHost: localhost:8080\r\nConnection: keep-alive\r\n\r\n"

T5: epoll_wait 返回，connFd=42 可读 (EPOLLIN)

T6: 主线程 DealRead_(&users_[42])
    → timer_->adjust(42, 60000)     ← 续命，超时推迟到 T6+60s
    → threadpool_->AddTask(OnRead_) ← 丢给工作线程

T7: 工作线程X OnRead_(&users_[42])
    → client->read()
      → readBuff_.ReadFd(42) → readv(42, iov, 2)
      → 数据全部读进 readBuff_
    → OnProcess(&users_[42])
      → client->process()
        → request_.parse(readBuff_)
          ├── REQUEST_LINE: "GET /index.html HTTP/1.1"
          │   → method_="GET", path_="/index.html", version_="1.1"
          ├── HEADERS: "Host: localhost:8080"
          │   → header_["Host"]="localhost:8080"
          ├── HEADERS: "Connection: keep-alive"
          │   → header_["Connection"]="keep-alive"
          └── HEADERS: "" (空行) → state_=FINISH

        → response_.MakeResponse(writeBuff_)
          ├── stat("./resources/index.html")  → 文件存在，code_=200
          ├── AddStateLine_: "HTTP/1.1 200 OK\r\n"
          ├── AddHeader_: "Connection: keep-alive\r\nContent-Type: text/html\r\n"
          ├── open("./resources/index.html") → mmap() → close()
          └── AddContent_: "Content-Length: 1234\r\n\r\n"
             (文件内容通过 mmap，不在 buffer 里)

        → iov_[0] = writeBuff_ (响应行+头)
        → iov_[1] = mmFile_ (文件内容)

      → 主线程 epoller_->ModFd(42, EPOLLOUT | EPOLLET | EPOLLONESHOT)

T8: epoll_wait 返回，connFd=42 可写 (EPOLLOUT)

T9: 主线程 DealWrite_(&users_[42])
    → timer_->adjust(42, 60000)     ← 又续命
    → threadpool_->AddTask(OnWrite_)

T10: 工作线程Y OnWrite_(&users_[42])
    → client->write()
      → writev(42, iov_, 2)
        ├── iov[0]: "HTTP/1.1 200 OK\r\nConnection: keep-alive\r\n..."
        └── iov[1]: <html><body>...  ← mmap 映射的文件，零拷贝！
      → ToWriteBytes() == 0  全部发完！

    → IsKeepAlive() == true
      → OnProcess(client) → 重置状态
      → ModFd(42, EPOLLIN | ...)  继续等待下一个请求

T11: 浏览器收到响应 → 渲染 index.html 页面

用户看到页面 ✓

... 如果 60 秒内用户再次点击链接，T5-T10 重演（长连接复用）
... 如果 60 秒无操作 → timer_.tick() 触发 → CloseConn_(42)
```

---

## 关键设计决策一览

| 设计 | 用了什么 | 解决什么问题 |
|------|----------|-------------|
| 连接管理 | `unordered_map<int, HttpConn>` | fd → HttpConn 的 O(1) 查找 |
| IO 模式 | epoll ET + 非阻塞 | 高并发，减少无效事件通知 |
| 线程安全 | EPOLLONESHOT | 一个 fd 同一时刻只有一个线程处理 |
| 读缓冲 | `readv` + 栈上 64KB | 一次系统调用读满两个缓冲区 |
| 写缓冲 | `writev` + mmap | 一次系统调用发出响应头+文件，且文件零拷贝 |
| 定时器 | 小根堆 + `unordered_map` | O(log n) 增删，O(1) 判超时（只看堆顶） |
| 线程池 | `std::function<void()>` + `std::bind` | 任意任务都能提交到线程池 |
| 数据库 | 连接池 + RAII + 信号量 | 复用连接，自动归还，阻塞限流 |
| 日志 | 单例 + 阻塞队列 + 后台线程 | 异步落盘，业务线程不阻塞在磁盘 IO |
| HTTP 解析 | 状态机 + 正则 | 分片数据也能正确解析 |
| 文件发送 | mmap + `writev` iov[1] | 文件内容不走用户态，省一次拷贝 |
