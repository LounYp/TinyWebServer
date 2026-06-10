# 第8课：HTTP 响应生成

---

## 一、HTTP 响应长什么样

```
HTTP/1.1 200 OK\r\n                     ← 状态行
Content-Type: text/html\r\n             ← 响应头
Content-Length: 1234\r\n                ← 响应头
Connection: keep-alive\r\n              ← 响应头
\r\n                                     ← 空行
<html><body>...</body></html>           ← 响应体（文件内容）
```

和请求结构类似：状态行 → 头部 → 空行 → 体。

---

## 二、核心函数

### 2.1 MakeResponse —— 生成完整响应

```cpp
void HttpResponse::MakeResponse(Buffer& buff) {
    // ① 判断请求的文件是否存在
    if(stat((srcDir_ + path_).data(), &mmFileStat_) < 0) {
        code_ = 404;
    } else if(mmFileStat_.st_mode & S_IFDIR) {
        code_ = 400;  // 请求的是目录，不是文件
    } else if(!(mmFileStat_.st_mode & S_IROTH)) {
        code_ = 403;  // 没有读权限
    } else {
        code_ = 200;  // 一切正常
    }
    
    ErrorHtml_();        // ② 如果是错误码，生成错误页面 HTML
    AddStateLine_(buff); // ③ 添加状态行
    AddHeader_(buff);    // ④ 添加响应头
    AddContent_(buff);   // ⑤ 添加响应体
}
```

### 2.2 AddStateLine_ —— 状态行

```cpp
void HttpResponse::AddStateLine_(Buffer& buff) {
    string status;
    if(CODE_STATUS.count(code_)) {
        status = CODE_STATUS.find(code_)->second;  // 200→"OK", 404→"Not Found"
    }
    buff.Append("HTTP/1.1 " + std::to_string(code_) + " " + status + "\r\n");
}

// 静态映射表
const unordered_map<int, string> HttpResponse::CODE_STATUS = {
    {200, "OK"},
    {400, "Bad Request"},
    {403, "Forbidden"},
    {404, "Not Found"},
};
```

### 2.3 AddHeader_ —— 响应头

```cpp
void HttpResponse::AddHeader_(Buffer& buff) {
    buff.Append("Connection: ");
    buff.Append(isKeepAlive_ ? "keep-alive\r\n" : "close\r\n");
    buff.Append("Content-Type: " + GetFileType_() + "\r\n");
}
```

`GetFileType_()` 根据文件后缀返回 MIME 类型：

```cpp
string HttpResponse::GetFileType_() {
    auto idx = path_.find_last_of('.');
    string suffix = (idx == string::npos) ? "default" : path_.substr(idx);
    // .html → text/html,  .jpg → image/jpeg,  .png → image/png
    return SUFFIX_TYPE.count(suffix) ? SUFFIX_TYPE.find(suffix)->second : "text/plain";
}
```

### 2.4 AddContent_ —— 响应体（核心：mmap 零拷贝）

```cpp
void HttpResponse::AddContent_(Buffer& buff) {
    int srcFd = open((srcDir_ + path_).data(), O_RDONLY);
    
    // ① mmap：把文件映射到内存（零拷贝！）
    mmFile_ = (char*)mmap(0, mmFileStat_.st_size, PROT_READ, MAP_PRIVATE, srcFd, 0);
    close(srcFd);
    
    buff.Append("Content-Length: " + std::to_string(mmFileStat_.st_size) + "\r\n\r\n");
    // ② 注意：文件内容不拷贝到 buffer！
    // 响应行+响应头在 buffer 里，文件内容用 mmap 映射的内存直接发
}
```

---

## 三、mmap 零拷贝原理

### 不用 mmap（两次拷贝）

```
磁盘 → 内核缓冲区 → 用户态缓冲区(buffer_) → socket
        ↑ 拷贝1         ↑ 拷贝2
```

### 用 mmap（一次拷贝）

```
磁盘 → 内核缓冲区(page cache) → socket
        ↑ mmap 映射到用户空间       ↑ sendfile/writev
```

mmap 让用户程序直接访问内核的页缓存，省去一次拷贝。对于大文件，性能提升明显。

### 核心 API

```cpp
#include <sys/mman.h>

void* mmap(addr, length, prot, flags, fd, offset);
//   返回映射区域的起始地址

int munmap(addr, length);
//   解除映射
```

`HttpResponse::UnmapFile()`：
```cpp
void HttpResponse::UnmapFile() {
    if(mmFile_) {
        munmap(mmFile_, mmFileStat_.st_size);
        mmFile_ = nullptr;
    }
}
```

---

## 四、知识点清单

### 知识点1：`stat` —— 获取文件信息

```cpp
#include <sys/stat.h>

struct stat fileStat;
stat("/path/to/file", &fileStat);
// fileStat.st_size — 文件大小
// fileStat.st_mode — 文件权限和类型
//   S_IFDIR  — 是否目录
//   S_IROTH  — 其他用户是否可读
```

### 知识点2：`open` / `close` —— 文件描述符

```cpp
int fd = open("file.html", O_RDONLY);  // 只读打开
// ... 用 mmap ...
close(fd);                               // 用完就关
```

mmap 建立映射后就可以 `close(fd)` 了，映射关系在 `munmap` 之前一直有效。

### 知识点3：MIME 类型映射

```
.html  → text/html
.css   → text/css
.js    → text/javascript  
.jpg   → image/jpeg
.png   → image/png
.gif   → image/gif
.svg   → image/svg+xml
.ico   → image/x-icon
.mp3   → audio/mp3
.mp4   → video/mp4
.pdf   → application/pdf
default→ text/plain
```

浏览器根据 `Content-Type` 决定怎么渲染——HTML 就展示页面、图片就显示图片、PDF 就下载。

---

## 五、需要掌握的程度

1. HTTP 响应的四段结构是什么？
2. `MakeResponse` 的判断逻辑是什么（200/400/403/404）？
3. mmap 为什么比 read 快？快在哪？
4. `Content-Type` 的作用是什么？
5. 文件内容为什么不需要拷进 buffer？

---

## 六、练习任务

1. 精读 `code/http/httpresponse.h`
2. 实现 `httpresponse.cpp`（所有成员函数）
3. 编译通过
