# 第9课：HTTP 连接 + Epoller + WebServer

---

## 一、架构总览

这是最后三块拼图，拼起来就是完整的服务器：

```
         浏览器
           │  TCP
           ▼
    ┌──────────────┐
    │   WebServer   │  ← 主控：启动、事件循环
    │               │
    │  ┌─────────┐  │
    │  │ Epoller │  │  ← epoll 封装：监听 fd 事件
    │  └────┬────┘  │
    │       │ 有事件 │
    │  ┌────▼────┐  │
    │  │HttpConn │  │  ← 单个连接：读请求 → 解析 → 生成响应 → 写响应
    │  │  read() │  │
    │  │ process()│ │
    │  │ write() │  │
    │  └─────────┘  │
    │       │        │
    │  ┌────▼────┐  │
    │  │ThreadPool│ │  ← 线程池：HTTP 解析交给工作线程
    │  └─────────┘  │
    └──────────────┘
```

---

## 二、Epoller —— epoll 封装

### 核心 API

```cpp
class Epoller {
    int epollFd_;                          // epoll 实例的文件描述符
    std::vector<struct epoll_event> events_;  // 就绪事件数组
};
```

### epoll 三步走

```cpp
// ① 创建 epoll 实例
epollFd_ = epoll_create(512);

// ② 注册要监听的文件描述符
struct epoll_event ev;
ev.events = EPOLLIN | EPOLLET | EPOLLONESHOT;  // 读事件 + ET 模式 + 一次性触发
ev.data.fd = fd;
epoll_ctl(epollFd_, EPOLL_CTL_ADD, fd, &ev);

// ③ 等待事件
int n = epoll_wait(epollFd_, events_.data(), events_.size(), timeoutMs);
// 返回就绪的 fd 数量，事件数据填充在 events_ 里
```

### ET 模式 + EPOLLONESHOT

| 参数 | 作用 |
|------|------|
| `EPOLLET` | 边沿触发：数据到了只通知一次，必须循环读完 |
| `EPOLLONESHOT` | 一次性触发：处理完一个事件后自动摘除，下次要重新注册 |

两者配合：保证一个 fd 的同一个事件只由一个线程处理，避免多线程竞争。

---

## 三、HttpConn —— 单连接管理

### 工作流程

```cpp
// ① 读数据：从 socket 读到 Buffer
ssize_t HttpConn::read(int* saveErrno) {
    ssize_t len = readBuff_.ReadFd(fd_, saveErrno);  // Buffer::ReadFd
    return len;
}

// ② 处理：解析请求 + 生成响应
bool HttpConn::process() {
    if(request_.parse(readBuff_)) {        // 解析 HTTP 请求
        response_.Init(srcDir, request_.path(), request_.IsKeepAlive(), 200);
        response_.MakeResponse(writeBuff_); // 生成 HTTP 响应
        // 用 iovec 准备好要写的数据（分散写）
        iov_[0].iov_base = (void*)writeBuff_.Peek();
        iov_[0].iov_len = writeBuff_.ReadableBytes();
        iov_[1].iov_base = response_.File();      // mmap 的文件内容（零拷贝！）
        iov_[1].iov_len = response_.FileLen();
        iovCnt_ = 2;
        return true;
    }
    return false;
}

// ③ 写响应：把缓冲区和 mmap 文件发出去
ssize_t HttpConn::write(int* saveErrno) {
    ssize_t len = writev(fd_, iov_, iovCnt_);  // 分散写（零拷贝！）
    // 更新 iov_ 的指针，可能分多次写完
    return len;
}
```

### read + process + write 的串联

```
客户端发数据 → epoll 通知 EPOLLIN
  → WebServer 调 OnRead_
    → HttpConn::read()  → Buffer::ReadFd()
    → WebServer 调 OnProcess → 提交到线程池
      → HttpConn::process()
        → HttpRequest::parse()      // 解析请求
        → HttpResponse::MakeResponse()  // 生成响应
    → epoll 重新注册 EPOLLOUT
  → epoll 通知 EPOLLOUT
    → WebServer 调 OnWrite_
      → HttpConn::write() → writev()  // 发送响应
```

---

## 四、WebServer —— 主服务器

### 初始化

```cpp
bool WebServer::InitSocket_() {
    listenFd_ = socket(AF_INET, SOCK_STREAM, 0);       // ① 创建 socket
    SetFdNonblock(listenFd_);                            // ② 设为非阻塞
    
    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;                   // ③ 监听所有网卡
    addr.sin_port = htons(port_);                        // ④ 端口
    
    bind(listenFd_, (struct sockaddr*)&addr, sizeof(addr));  // ⑤ 绑定
    listen(listenFd_, 6);                                     // ⑥ 监听
    
    epoller_->AddFd(listenFd_, EPOLLIN | EPOLLET);       // ⑦ 注册到 epoll
    return true;
}
```

### 事件循环

```cpp
void WebServer::Start() {
    while(!isClose_) {
        int eventCnt = epoller_->Wait(timeoutMS_);   // ① 等待事件
        
        for(int i = 0; i < eventCnt; i++) {
            int fd = epoller_->GetEventFd(i);
            uint32_t events = epoller_->GetEvents(i);
            
            if(fd == listenFd_) {
                DealListen_();           // ② 新连接
            } else if(events & EPOLLIN) {
                OnRead_(&users_[fd]);    // ③ 读事件 → 读数据 → 提交线程池
            } else if(events & EPOLLOUT) {
                OnWrite_(&users_[fd]);   // ④ 写事件 → 发送响应
            }
        }
    }
}
```

### 处理流程

```cpp
void WebServer::DealListen_() {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    
    int fd = accept(listenFd_, (struct sockaddr*)&addr, &len);   // ① 接受连接
    AddClient_(fd, addr);                                         // ② 加入管理
}

void WebServer::OnRead_(HttpConn* client) {
    int readErrno = 0;
    ssize_t len = client->read(&readErrno);       // ① 读数据
    
    if(len > 0) {
        OnProcess(client);                         // ② 提交给线程池
        threadpool_->AddTask(
            std::bind(&WebServer::OnProcess, this, client)
        );
    } else {
        CloseConn_(client);                        // ③ 对方关了或读出错
    }
}

void WebServer::OnProcess(HttpConn* client) {
    if(client->process()) {                        // ① 解析 + 生成响应
        epoller_->ModFd(client->GetFd(), connEvent_ | EPOLLOUT);  // ② 注册写事件
    } else {
        epoller_->ModFd(client->GetFd(), connEvent_ | EPOLLIN);   // 还需要继续读
    }
}

void WebServer::OnWrite_(HttpConn* client) {
    int writeErrno = 0;
    ssize_t len = client->write(&writeErrno);      // ① 发送响应
    
    if(client->ToWriteBytes() == 0) {
        // ② 全部发完 → 如果是长连接就继续读，否则关闭
        if(client->IsKeepAlive()) {
            OnProcess(client);                      // 重置状态，等待下一个请求
        } else {
            CloseConn_(client);
        }
    }
}
```

---

## 五、一个请求的完整旅程

```
① 浏览器连接 localhost:8080
    ↓
② epoll 检测到 listenFd_ 有 EPOLLIN
    ↓
③ DealListen_() → accept() → 得到 connFd
    ↓
④ epoll 注册 connFd 的 EPOLLIN 事件
    ↓
⑤ 浏览器发送 HTTP 请求
    ↓
⑥ epoll 检测到 connFd 有 EPOLLIN
    ↓
⑦ OnRead_() → HttpConn::read() → readv 读到 Buffer
    ↓
⑧ 提交到线程池 → HttpConn::process()
    ├── HttpRequest::parse()  → 状态机 + 正则解析
    └── HttpResponse::MakeResponse() → mmap 文件 + 拼响应头
    ↓
⑨ epoll 注册 connFd 的 EPOLLOUT 事件
    ↓
⑩ epoll 检测到 connFd 有 EPOLLOUT
    ↓
⑪ OnWrite_() → HttpConn::write() → writev 发送
    ├── iov[0] = Buffer（响应头）
    └── iov[1] = mmap 文件（零拷贝）
    ↓
⑫ 全部发完 → 短连接关闭 / 长连接继续等待下一个请求
```

---

## 六、知识点清单

### 知识点1：Socket 网络编程

```cpp
socket()  → bind() → listen() → accept() → send()/recv() → close()
```

### 知识点2：epoll 三件套

```cpp
epoll_create()  → epoll_ctl(ADD/MOD/DEL) → epoll_wait()
```

### 知识点3：非阻塞 IO

```cpp
fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
```

ET 模式必须配合非阻塞 IO——如果阻塞，读不完数据就卡住了。

### 知识点4：ET vs LT

| | ET（边沿触发） | LT（电平触发） |
|------|-----------|-----------|
| 通知次数 | 只通知一次 | 没处理完反复通知 |
| 读数据 | 必须循环读到 EAGAIN | 可以只读一次 |
| 性能 | 高（减少重复通知） | 低（可能无效通知） |

---

## 七、需要掌握的程度

1. epoll 的三个系统调用分别做什么？
2. ET 和 LT 的区别？为什么 ET 必须配合非阻塞 IO？
3. EPOLLONESHOT 的作用？
4. HttpConn 的 read → process → write 完整流程？
5. writev 里 iov[0] 和 iov[1] 分别是什么？为什么这样设计？
6. WebServer 的 Start() 事件循环逻辑？
7. 长连接和短连接的处理有什么区别？

---

## 八、练习任务

1. 实现 `epoller.cpp`、`httpconn.cpp`、`webserver.cpp`
2. 实现 `main.cpp`（解析命令行参数、初始化所有模块、调用 Start()）
3. 编译完整项目，跑起来
4. 浏览器访问 `http://localhost:8080/`
