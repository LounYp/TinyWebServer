# TinyWebServer 改进与增强计划

---

## 一、高性价比（2-3 天可完成）

### 1. WebBench 压测 + 性能调优

**做法**：
```bash
cd webbench-1.5 && make
./webbench -c 100 -t 10 http://127.0.0.1:8080/
./webbench -c 1000 -t 30 http://127.0.0.1:8080/
```

**优化方向**：
- 调整线程池大小，观察不同线程数对 QPS 的影响
- 调整 Buffer 初始大小（1024 → 4096），减少扩容次数
- 检查日志等级过滤是否生效（LOG_DEBUG 在生产关掉）

**简历表述**：通过压测定位线程池锁竞争与缓冲区频繁扩容问题，优化后 QPS 提升 XX%。

---

### 2. Makefile 替换为 CMake

**做法**：新建 `CMakeLists.txt`，用 CMake 管理编译。

```cmake
cmake_minimum_required(VERSION 3.10)
project(TinyWebServer)
set(CMAKE_CXX_STANDARD 14)
add_executable(server ${SOURCES})
target_link_libraries(server pthread mysqlclient)
```

**简历表述**：使用 CMake 构建系统，支持跨平台编译。

---

### 3. 配置文件解析

**做法**：新增 `config.json` 或 `config.ini`，启动时加载。

```json
{
    "port": 8080,
    "thread_num": 8,
    "timeout_ms": 60000,
    "log_level": 1,
    "mysql": {
        "host": "127.0.0.1",
        "port": 3306,
        "user": "root",
        "password": "123456",
        "db": "webserver"
    }
}
```

**简历表述**：支持 JSON 配置文件，模块参数可运行时调整，无需重新编译。

---

### 4. 补充单元测试

**做法**：为每个模块写测试用例。

| 模块 | 测试内容 |
|------|----------|
| Buffer | 扩容、整理、readv 溢出场景 |
| BlockQueue | 多生产者/多消费者并发 push/pop |
| HttpRequest | GET 请求解析、POST 请求解析、错误报文 |
| HeapTimer | 添加、超时触发、动态调整 |

**简历表述**：编写各模块单元测试，覆盖正常路径与异常边界。

---

## 二、中等性价比（1-2 周）

### 5. Docker 容器化

**做法**：写 `Dockerfile` + `docker-compose.yml`。

```dockerfile
FROM ubuntu:22.04
RUN apt update && apt install -y g++ libmysqlclient-dev
COPY . /app
WORKDIR /app
RUN make
CMD ["./bin/server"]
```

**简历表述**：Docker 容器化部署，一键拉取运行。

---

### 6. Keep-Alive 长连接完善

**做法**：
- 长连接请求计数的上限（超过 N 次自动关闭）
- 长连接空闲超时（不同于请求处理超时）
- HTTP 流水线（pipelining）：一个连接上连续收到多个请求，依次处理

**简历表述**：实现 HTTP/1.1 Keep-Alive 长连接，支持连接复用与流水线请求，减少 TCP 握手开销。

---

### 7. 文件上传（multipart/form-data）

**做法**：扩展 `HttpRequest::ParseBody_`，支持解析 multipart 格式。

```
Content-Type: multipart/form-data; boundary=----WebKitFormBoundary

------WebKitFormBoundary
Content-Disposition: form-data; name="file"; filename="photo.jpg"
Content-Type: image/jpeg

<二进制文件数据>
------WebKitFormBoundary--
```

**简历表述**：支持 multipart/form-data 文件上传，解析 MIME 边界与二进制文件体。

---

### 8. 内存池

**做法**：

为 `HttpConn` 对象实现简单的固定大小内存池：

```cpp
class MemoryPool {
    std::vector<HttpConn*> freeList_;    // 空闲对象链表
    HttpConn* Allocate();                // 从空闲链表取，省去 new
    void Deallocate(HttpConn*);          // 归还到空闲链表，省去 delete
};
```

**简历表述**：实现固定大小内存池管理 HTTP 连接对象，减少频繁 new/delete 导致的内存碎片。

---

## 三、长期改进（2-4 周）

### 9. HTTPS/TLS 支持

**做法**：引入 OpenSSL，在 TCP 层之上加 TLS 握手。

```cpp
#include <openssl/ssl.h>
SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
SSL* ssl = SSL_new(ctx);
SSL_set_fd(ssl, fd);
SSL_accept(ssl);   // TLS 握手
SSL_read/SSL_write // 加密读写
```

**简历表述**：基于 OpenSSL 实现 HTTPS 加密传输，支持 TLS 握手与会话密钥协商。

---

### 10. CSDN/掘金 博客输出

**做法**：把学习过程写成系列文章。

| 篇目 | 内容 |
|------|------|
| 第 1 篇 | Buffer：从固定数组到自动扩容 |
| 第 2 篇 | 阻塞队列：条件变量怎么让线程优雅等待 |
| 第 3 篇 | 异步日志：为什么工作线程不该直接写磁盘 |
| 第 4 篇 | 线程池：从无到有手写一个 |
| 第 5 篇 | HTTP 解析：状态机 + 正则 |
| 第 6 篇 | epoll + Reactor：一个请求的完整旅程 |

每篇 1000 字左右，贴代码片段 + 手绘图。面试官搜到会直接问"你这篇博客里写的那个点"。

---

## 执行顺序建议

```
学完全部模块后：
  Week 1:  CMake + 配置文件 + WebBench 跑出数据
  Week 2:  单元测试 + Dockerfile
  Week 3:  Keep-Alive / 文件上传 / 内存池 三选一
  长期:    每一两周写一篇博客
```

完成前 4 项（高性价比），简历质量就能提升一个档次。
