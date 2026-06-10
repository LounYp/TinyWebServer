#include "httpconn.h"

using namespace std;

// 静态成员定义
bool HttpConn::isET = true;
const char* HttpConn::srcDir = "./resources";
atomic<int> HttpConn::userCount(0);

HttpConn::HttpConn() {
    fd_ = -1;
    addr_ = {0};
    isClose_ = true;
    iovCnt_ = 0;
    iov_[0].iov_base = nullptr;
    iov_[0].iov_len = 0;
    iov_[1].iov_base = nullptr;
    iov_[1].iov_len = 0;
}

HttpConn::~HttpConn() {
    Close();
}

void HttpConn::init(int sockFd, const sockaddr_in& addr) {
    fd_ = sockFd;
    addr_ = addr;
    isClose_ = false;
    iovCnt_ = 0;
    readBuff_.RetrieveAll();
    writeBuff_.RetrieveAll();
    userCount++;
}

// ---- 读 ----

ssize_t HttpConn::read(int* saveErrno) {
    ssize_t len = 0;
    if (isET) {
        // ET 模式：循环读直到 EAGAIN
        while (true) {
            ssize_t ret = readBuff_.ReadFd(fd_, saveErrno);
            if (ret <= 0) break;
            len += ret;
        }
    } else {
        len = readBuff_.ReadFd(fd_, saveErrno);
    }
    return len;
}

// ---- 写 ----

ssize_t HttpConn::write(int* saveErrno) {
    ssize_t len = 0;
    while (true) {
        ssize_t ret = writev(fd_, iov_, iovCnt_);
        if (ret < 0) {
            *saveErrno = errno;
            break;
        }
        len += ret;

        // 全部发完了
        if (ToWriteBytes() == 0) break;

        // 部分发送：更新 iov 指针和长度
        while (ret > 0) {
            if ((size_t)ret >= iov_[0].iov_len) {
                ret -= iov_[0].iov_len;
                iov_[0].iov_len = 0;
                if (iovCnt_ > 1) {
                    // iov[0] 发完了，把 iov[1] 移到前面
                    iov_[0] = iov_[1];
                    iovCnt_ = 1;
                }
            } else {
                iov_[0].iov_base = (char*)iov_[0].iov_base + ret;
                iov_[0].iov_len -= ret;
                ret = 0;
            }
        }
    }
    return len;
}

// ---- 处理 HTTP 请求 ----

bool HttpConn::process() {
    request_.Init();

    // ① 解析 HTTP 请求
    if (!request_.parse(readBuff_)) {
        return false;  // 数据不够
    }

    // ② 生成 HTTP 响应
    response_.Init(srcDir, request_.path(), request_.IsKeepAlive(), 200);
    response_.MakeResponse(writeBuff_);

    // ③ 准备 iovec
    iov_[0].iov_base = (void*)writeBuff_.Peek();
    iov_[0].iov_len = writeBuff_.ReadableBytes();
    iovCnt_ = 1;

    if (response_.File() && response_.FileLen() > 0) {
        iov_[1].iov_base = response_.File();
        iov_[1].iov_len = response_.FileLen();
        iovCnt_ = 2;
    }

    return true;
}

void HttpConn::Close() {
    response_.UnmapFile();
    if (!isClose_) {
        isClose_ = true;
        userCount--;
        close(fd_);
    }
}

int HttpConn::GetFd() const { return fd_; }
int HttpConn::GetPort() const { return ntohs(addr_.sin_port); }

const char* HttpConn::GetIP() const {
    return inet_ntoa(addr_.sin_addr);
}

sockaddr_in HttpConn::GetAddr() const { return addr_; }
