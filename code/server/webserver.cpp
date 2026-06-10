#include "webserver.h"

WebServer::WebServer(
    int port, int trigMode, int timeoutMS,
    int sqlPort, const char* sqlUser, const char* sqlPwd,
    const char* dbName, int connPoolNum, int threadNum,
    bool openLog, int logLevel, int logQueSize)
    : port_(port),
      openLinger_(false),
      timeoutMS_(timeoutMS),
      isClose_(false),
      listenFd_(-1),
      srcDir_(nullptr) {

    // 1. 初始化事件模式
    InitEventMode_(trigMode);

    // 2. 创建监听 socket
    if (!InitSocket_()) {
        isClose_ = true;
    }

    // 3. 日志已在外部初始化，这里只记录状态
    if (openLog) {
        Log::Instance()->init(logLevel, "./log", ".log", logQueSize);
        LOG_INFO("========== Server init ==========");
        LOG_INFO("Port:%d", port_);
    }

    // 4. 数据库连接池
    SqlConnPool::Instance()->Init("localhost", sqlPort, sqlUser,
                                   sqlPwd, dbName, connPoolNum);

    // 5. 定时器
    timer_ = make_unique<HeapTimer>();

    // 6. 线程池
    threadpool_ = make_unique<ThreadPool>(threadNum);

    // 7. Epoller
    epoller_ = make_unique<Epoller>();
}

WebServer::~WebServer() {
    isClose_ = true;
    if (listenFd_ >= 0) close(listenFd_);
}

// ---- 工具函数 ----

int WebServer::SetFdNonblock(int fd) {
    return fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
}

void WebServer::InitEventMode_(int trigMode) {
    // trigMode 控制 listenFd 和 connFd 各自用 ET 还是 LT
    // 0: LT+LT, 1: LT+ET, 2: ET+LT, 3: ET+ET
    listenEvent_ = EPOLLIN;
    connEvent_ = EPOLLIN | EPOLLONESHOT;

    switch (trigMode) {
    case 0: break;                              // LT + LT
    case 1: connEvent_ |= EPOLLET;   break;     // LT + ET
    case 2: listenEvent_ |= EPOLLET; break;     // ET + LT
    case 3:
        listenEvent_ |= EPOLLET;
        connEvent_ |= EPOLLET;
        break;
    default:
        listenEvent_ |= EPOLLET;
        connEvent_ |= EPOLLET;
        break;
    }
    HttpConn::isET = (connEvent_ & EPOLLET) != 0;
}

// ---- 监听 socket 初始化 ----

bool WebServer::InitSocket_() {
    listenFd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listenFd_ < 0) {
        LOG_ERROR("Create socket error!");
        return false;
    }

    // 优雅关闭：关闭时尽量把缓冲区数据发完
    struct linger optLinger = {0};
    if (openLinger_) {
        optLinger.l_onoff = 1;
        optLinger.l_linger = 1;
        setsockopt(listenFd_, SOL_SOCKET, SO_LINGER, &optLinger, sizeof(optLinger));
    }

    // 端口复用
    int optval = 1;
    setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval));

    // 绑定
    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port_);
    if (bind(listenFd_, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        LOG_ERROR("Bind error!");
        return false;
    }

    // 监听
    if (listen(listenFd_, 6) < 0) {
        LOG_ERROR("Listen error!");
        return false;
    }

    SetFdNonblock(listenFd_);
    epoller_->AddFd(listenFd_, listenEvent_ | EPOLLIN);
    return true;
}

// ---- 新连接 ----

void WebServer::AddClient_(int fd, sockaddr_in addr) {
    users_[fd].init(fd, addr);
    timer_->add(fd, timeoutMS_,
                bind(&WebServer::CloseConn_, this, &users_[fd]));
    epoller_->AddFd(fd, EPOLLIN | connEvent_);
    SetFdNonblock(fd);
}

void WebServer::DealListen_() {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);

    while (true) {
        int fd = accept(listenFd_, (struct sockaddr*)&addr, &len);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            continue;
        }
        if (fd >= MAX_FD) {
            close(fd);
            continue;
        }
        AddClient_(fd, addr);
    }
}

// ---- 读 ----

void WebServer::DealRead_(HttpConn* client) {
    ExtentTime_(client);
    threadpool_->AddTask(bind(&WebServer::OnRead_, this, client));
}

void WebServer::OnRead_(HttpConn* client) {
    int readErrno = 0;
    ssize_t len = client->read(&readErrno);

    if (len > 0) {
        OnProcess(client);
    } else {
        CloseConn_(client);
    }
}

// ---- 处理 ----

void WebServer::OnProcess(HttpConn* client) {
    if (client->process()) {
        epoller_->ModFd(client->GetFd(), connEvent_ | EPOLLOUT);
    } else {
        epoller_->ModFd(client->GetFd(), connEvent_ | EPOLLIN);
    }
}

// ---- 写 ----

void WebServer::DealWrite_(HttpConn* client) {
    ExtentTime_(client);
    threadpool_->AddTask(bind(&WebServer::OnWrite_, this, client));
}

void WebServer::OnWrite_(HttpConn* client) {
    int writeErrno = 0;
    ssize_t len = client->write(&writeErrno);

    if (client->ToWriteBytes() == 0) {
        // 全部发完
        if (client->IsKeepAlive()) {
            OnProcess(client);  // 长连接：重置并等待下一个请求
        } else {
            CloseConn_(client);
        }
    } else if (len < 0) {
        CloseConn_(client);
    } else {
        epoller_->ModFd(client->GetFd(), connEvent_ | EPOLLOUT);  // 继续发剩余
    }
}

// ---- 关闭 ----

void WebServer::CloseConn_(HttpConn* client) {
    epoller_->DelFd(client->GetFd());
    client->Close();
    timer_->doWork(client->GetFd());
}

void WebServer::ExtentTime_(HttpConn* client) {
    timer_->adjust(client->GetFd(), timeoutMS_);
}

void WebServer::SendError_(int fd, const char* info) {
    int ret = send(fd, info, strlen(info), 0);
    if (ret < 0) {
        LOG_WARN("send error to fd %d failed", fd);
    }
    close(fd);
}

// ---- 主循环 ----

void WebServer::Start() {
    if (!isClose_) {
        LOG_INFO("========== Server start ==========");
    }

    while (!isClose_) {
        int eventCnt = epoller_->Wait(timeoutMS_);

        // 先处理超时
        timer_->tick();

        for (int i = 0; i < eventCnt; i++) {
            int fd = epoller_->GetEventFd(i);
            uint32_t events = epoller_->GetEvents(i);

            if (fd == listenFd_) {
                DealListen_();
            } else if (events & (EPOLLRDHUP | EPOLLHUP | EPOLLERR)) {
                CloseConn_(&users_[fd]);
            } else if (events & EPOLLIN) {
                DealRead_(&users_[fd]);
            } else if (events & EPOLLOUT) {
                DealWrite_(&users_[fd]);
            }
        }
    }
}
