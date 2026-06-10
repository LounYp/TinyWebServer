# 第7课：HTTP 请求解析 —— 状态机 + 正则

---

## 一、HTTP 请求长什么样？

打开浏览器，输入 `http://localhost:8080/index.html`，浏览器会向服务器发送这样一段文本：

```
GET /index.html HTTP/1.1\r\n          ← 请求行（方法 + 路径 + 版本）
Host: localhost:8080\r\n              ← 请求头（Key: Value，可以有 N 行）
Connection: keep-alive\r\n            ← 请求头
\r\n                                   ← 空行（头部结束标志！）
(可选的请求体，POST 请求时有)           ← 请求体
```

三部分结构：**请求行 → 头部 → 体**，各部分用 `\r\n` 分隔，头部和体之间多一个空行。

### GET vs POST

```
GET /index.html HTTP/1.1          ← 参数跟在 URL 后面: /search?q=hello&page=2
Host: example.com
\r\n
                                   ← GET 没有请求体

POST /login HTTP/1.1              ← 参数放在请求体里
Host: example.com
Content-Type: application/x-www-form-urlencoded
Content-Length: 29\r\n
\r\n
username=admin&password=123456    ← 请求体
```

> **核心问题**：数据是分片到达的——一次 `read` 可能只读到 `"GET /in"`，下一次才读到 `"dex.html HTTP/1."`，再下一次 `"1\r\nHost: local"`……你怎么在半行数据里解析出完整结构？

---

## 二、解决方案：有限状态机（FSM）

### 2.1 什么是状态机？

把复杂的解析过程拆成 N 个**状态**，每个状态只做一件事，做完转移到下一个状态。状态机记住"上次解析到哪了"，数据分片到达也不怕。

### 2.2 HTTP 解析的四段状态机

```cpp
enum PARSE_STATE {
    REQUEST_LINE,   // 状态0：正在解析请求行
    HEADERS,        // 状态1：正在解析请求头
    BODY,           // 状态2：正在解析请求体
    FINISH          // 状态3：解析完成
};
```

```
数据到达
    │
    ▼
┌──────────────┐     解析完第一行     ┌──────────┐     遇到空行     ┌──────────┐     POST且有Content-Length    ┌──────────┐
│ REQUEST_LINE │ ─────────────────► │ HEADERS  │ ──────────────► │   BODY   │ ──────────────────────────► │  FINISH  │
│   解析请求行  │                    │ 逐行解析头 │                  │ 读请求体  │                              │  完成！   │
└──────────────┘                    └──────────┘                  └──────────┘                              └──────────┘
       │                                  │                            │
       │ 数据不够？return false            │ 数据不够？return false       │ 数据不够？return false
       │ 下次数据到了继续解析              │ 下次继续                    │ 下次继续
       ▼                                  ▼                            ▼
  等下一波数据                        等下一波数据                   等下一波数据
```

### 2.3 为什么状态机是正确方案？

| 方案 | 问题 |
|------|------|
| 一次性读完再解析 | 数据可能 10MB，内存爆了；而且你根本不知道数据啥时候读完 |
| 按行 split 后解析 | 数据可能只到了半行，split 出来是残缺的 |
| **状态机** | ✅ 收到多少解析多少，状态记住了"上次解析到哪"，新数据来了接着解析 |

---

## 三、数据结构设计

```cpp
class HttpRequest {
public:
    enum PARSE_STATE {
        REQUEST_LINE,   // 解析请求行
        HEADERS,        // 解析请求头
        BODY,           // 解析请求体
        FINISH,         // 完成
    };

private:
    PARSE_STATE state_;                                      // 当前状态
    std::string method_, path_, version_, body_;             // 请求行 + 请求体
    std::unordered_map<std::string, std::string> header_;    // 请求头: {"Host":"localhost", "Connection":"keep-alive"}
    std::unordered_map<std::string, std::string> post_;      // POST 参数: {"username":"admin", "password":"123"}

    // 静态配置
    static const std::unordered_set<std::string> DEFAULT_HTML;     // 默认页面名集合
    static const std::unordered_map<std::string, int> DEFAULT_HTML_TAG;  // 登录/注册判断
};
```

### 解析结果存哪？

```
原始数据：
  "GET /index.html HTTP/1.1\r\nHost: localhost\r\n\r\n"

解析后：
  method_  = "GET"
  path_    = "/index.html"
  version_ = "1.1"
  header_  = {"Host": "localhost"}
  body_    = ""  (GET 没有请求体)
  post_    = {}  (GET 没有 POST 参数)
  state_   = FINISH
```

---

## 四、核心函数详解

### 4.1 `parse()` —— 主入口（最重要的函数！）

```cpp
bool HttpRequest::parse(Buffer& buff) {
    if (buff.ReadableBytes() == 0) return false;

    const char* lineEnd = nullptr;
    const char* lineBegin = buff.Peek();  // 从缓冲区头部开始读

    // 逐行解析 —— 找 \r\n 作为行分隔符
    while ((lineEnd = strstr(lineBegin, "\r\n")) != nullptr) {

        // ① 提取这一行（不含 \r\n）
        std::string line(lineBegin, lineEnd - lineBegin);

        // ② 根据当前状态，分发给对应处理函数
        switch (state_) {
        case REQUEST_LINE:
            if (!ParseRequestLine_(line)) return false;  // 第一行格式错误
            state_ = HEADERS;  // → 进入下一个状态
            break;

        case HEADERS:
            if (line.empty()) {
                // 空行 = 头部结束标志！
                if (method_ == "POST" && header_.count("Content-Length")) {
                    state_ = BODY;  // POST 请求 → 还要读请求体
                } else {
                    state_ = FINISH; // GET 请求 → 解析完成！
                }
            } else {
                ParseHeader_(line);  // 逐行解析 Key: Value
            }
            break;

        case BODY:
            ParseBody_(line);   // 解析 POST 请求体
            state_ = FINISH;
            break;

        case FINISH:
            break;  // 不应该走到这里
        }

        // ③ 消费掉这一行（含 \r\n），读指针前进
        buff.Retrieve(lineEnd - buff.Peek() + 2);
        lineBegin = buff.Peek();  // 指向下一行开头
    }

    return state_ == FINISH;
}
```

**关键逻辑**（逐行解读）：

```
第1步: lineBegin 指向 buffer 的开头
         ↓
第2步: strstr(lineBegin, "\r\n") 找第一个行尾
         ↓
第3步: 找到了 → 切出这一行 → switch(state_) 分发给处理函数
         ↓
第4步: buff.Retrieve(行长度+2) → 消费掉这一行（2 = \r\n 两个字符）
         ↓
第5步: lineBegin 前进到下一行 → 回到第2步继续
         ↓
第6步: strstr 返回 nullptr → 没有完整的行了（数据只到了半行）
         ↓
第7步: 退出 while，return state_ == FINISH
       → true:  解析完成！可以生成响应了
       → false: 数据不够，等下次数据到达再接着解析
```

### 4.2 `ParseRequestLine_()` —— 解析第一行

```cpp
bool HttpRequest::ParseRequestLine_(const std::string& line) {
    // 正则: 匹配 "(方法) (路径) HTTP/(版本)"
    std::regex pattern("^([^ ]*) ([^ ]*) HTTP/([^ ]*)$");
    std::smatch match;

    if (std::regex_match(line, match, pattern)) {
        method_  = match[1];   // "GET" / "POST"
        path_    = match[2];   // "/index.html" / "/login"
        version_ = match[3];   // "1.1"
        ParsePath_();          // 处理路径（默认页、后缀映射等）
        return true;
    }
    return false;
}
```

**正则拆解**：

```
^([^ ]*) ([^ ]*) HTTP/([^ ]*)$
 │  │  │   │  │   │      │  │
 │  │  │   │  │   │      │  └─ 字符串结尾
 │  │  │   │  │   │      └── 第三个捕获组: 版本号（匹配非空格字符）
 │  │  │   │  │   └── "HTTP/" 字面量
 │  │  │   │  └── 字面量空格
 │  │  │   └── 第二个捕获组: 路径（匹配非空格字符）
 │  │  └── 字面量空格
 │  └── 第一个捕获组: 方法名（匹配非空格字符）
 └── 字符串开头

对 "GET /index.html HTTP/1.1" 匹配结果:
  match[0] = "GET /index.html HTTP/1.1"   (完整匹配)
  match[1] = "GET"                         (第一个括号)
  match[2] = "/index.html"                 (第二个括号)
  match[3] = "1.1"                         (第三个括号)
```

### 4.3 `ParsePath_()` —— 路径处理

```cpp
void HttpRequest::ParsePath_() {
    if (path_ == "/") {
        path_ = "/index.html";   // 根路径 → 默认首页
    } else if (DEFAULT_HTML.count(path_)) {
        // 如果路径是默认页面名，补上 .html 后缀
        // 比如: /login → /login.html
    }

    // 检查是否是登录/注册请求
    if (DEFAULT_HTML_TAG.count(path_)) {
        int tag = DEFAULT_HTML_TAG.find(path_)->second;
        // tag=0: 登录页面
        // tag=1: 注册页面
    }
}
```

**DEFAULT_HTML**：服务器支持的默认页面集合，比如 `{"/login", "/register", "/welcome"}`。

**DEFAULT_HTML_TAG**：给每个页面打标签：
```cpp
const std::unordered_map<std::string, int> HttpRequest::DEFAULT_HTML_TAG = {
    {"/login.html", 0},     // 0 = 登录
    {"/register.html", 1},  // 1 = 注册
};
```

### 4.4 `ParseHeader_()` —— 逐行解析请求头

```cpp
void HttpRequest::ParseHeader_(const std::string& line) {
    // 正则: 匹配 "Key: Value" → "Host: localhost:8080"
    std::regex pattern("^([^:]*): ?(.*)$");
    std::smatch match;

    if (std::regex_match(line, match, pattern)) {
        header_[match[1]] = match[2];  // 存入 map
    }
}
```

```
输入:  "Host: localhost:8080"
输出:  header_["Host"] = "localhost:8080"

输入:  "Connection: keep-alive"
输出:  header_["Connection"] = "keep-alive"

输入:  ""  (空行)
→ 不会进这个函数，parse() 检测到空行直接切换状态
```

**正则拆解**：
```
^([^:]*): ?(.*)$
  │      │ │  │
  │      │ │  └── 第二个捕获组: 值（冒号后的所有内容）
  │      │ └── 可选空格（因为很多请求冒号后有个空格）
  │      └── 字面量冒号
  └── 第一个捕获组: 键（冒号前的内容）
```

### 4.5 `ParseBody_()` / `ParsePost_()` / `ParseFromUrlencoded_()` —— POST 请求体解析

```cpp
void HttpRequest::ParseBody_(const std::string& line) {
    body_ = line;      // 保存原始请求体
    ParsePost_();       // 解析 POST 参数
}

void HttpRequest::ParsePost_() {
    if (method_ == "POST"
        && header_["Content-Type"] == "application/x-www-form-urlencoded") {
        ParseFromUrlencoded_();  // 解析 URL 编码格式的表单数据
    }
}

void HttpRequest::ParseFromUrlencoded_() {
    // body_ = "username=admin&password=123%20456"
    //                                     ↑ %20 = 空格

    // ① 按 & 拆分成多个键值对
    //    "username=admin"  "password=123%20456"

    // ② 每个键值对按 = 拆分
    //    key="username", value="admin"
    //    key="password", value="123 456"  (%20 被解码为空格)

    // ③ 存入 post_ map
    //    post_["username"] = "admin"
    //    post_["password"] = "123 456"
}
```

### 4.6 `UserVerify()` —— 用户名密码验证

```cpp
static bool HttpRequest::UserVerify(const std::string& name,
                                     const std::string& pwd,
                                     bool isLogin) {
    // ① 从连接池借一个 MySQL 连接
    MYSQL* sql;
    SqlConnRAII raii(&sql, SqlConnPool::Instance());  // RAII，自动归还

    // ② 查询用户是否存在
    char order[256] = {0};
    snprintf(order, 256,
        "SELECT username, password FROM user WHERE username='%s' LIMIT 1",
        name.c_str());

    if (mysql_query(sql, order)) return false;       // SQL 执行失败

    MYSQL_RES* res = mysql_store_result(sql);        // 拿结果集

    if (isLogin) {
        // ③ 登录: 取出数据库里的密码，比较
        MYSQL_ROW row = mysql_fetch_row(res);
        return (row && pwd == row[1]);               // row[0]=username, row[1]=password
    } else {
        // ④ 注册: 用户名不存在就插入
        if (!mysql_fetch_row(res)) {
            snprintf(order, 256,
                "INSERT INTO user(username, password) VALUES('%s','%s')",
                name.c_str(), pwd.c_str());
            return !mysql_query(sql, order);
        }
    }
    return false;
}
```

> **安全警示**：这段代码直接把用户输入拼进 SQL，有 **SQL 注入** 风险。如果用户输入 `' OR '1'='1`，SQL 变成 `WHERE username='' OR '1'='1' LIMIT 1`，绕过密码验证。改进方案：用**参数化查询（prepared statement）**。

### 4.7 `ConverHex()` —— 16进制转10进制

```cpp
static int HttpRequest::ConverHex(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;  // 不是合法的16进制字符
}
```

**用在哪**：URL 解码时，`%20` 中的 `2` 和 `0` 要转成十进制。`%2F` → `ConverHex('2') * 16 + ConverHex('F')` = `2 * 16 + 15 = 47` → 对应 ASCII 字符 `/`。

---

## 五、知识点清单

### 知识点1：有限状态机（FSM）

**定义**：系统在 N 个确定的状态之间，根据输入条件转换。

**HTTP 解析的 FSM**：

```
状态转移表:
┌──────────────┬──────────────────┬─────────────────┐
│   当前状态    │      条件         │    下一状态      │
├──────────────┼──────────────────┼─────────────────┤
│ REQUEST_LINE │ 解析成功          │ HEADERS         │
│ REQUEST_LINE │ 解析失败          │ (return false)  │
│ HEADERS      │ 遇到空行 + POST   │ BODY            │
│ HEADERS      │ 遇到空行 + GET    │ FINISH          │
│ HEADERS      │ 非空行            │ HEADERS (继续)  │
│ BODY         │ 读完了            │ FINISH          │
└──────────────┴──────────────────┴─────────────────┘
```

**状态机的优势**：
- 数据分片到达也能处理（状态记住了进度）
- 每个状态独立，逻辑清晰，好调试
- 加一个新状态不影响旧代码

### 知识点2：`std::regex` —— C++ 正则表达式

```cpp
#include <regex>

// std::regex  — 正则表达式对象（编译后）
// std::smatch — 匹配结果（smatch = string match）

std::regex pattern(R"(^([^:]*): ?(.*)$)");  // R"(...)" 是原始字符串，不用转义
std::smatch match;
std::string line = "Host: localhost";

if (std::regex_match(line, match, pattern)) {
    match[0];  // 完整匹配: "Host: localhost"
    match[1];  // 第一个括号: "Host"
    match[2];  // 第二个括号: "localhost"
    match.size();  // = 3（完整匹配 + 2个捕获组）
}
```

| 函数 | 作用 | 示例 |
|------|------|------|
| `regex_match` | **完全匹配**：整个字符串必须完全符合正则 | `regex_match("abc", regex("\\w+"))` → true |
| `regex_search` | **部分匹配**：字符串中任意位置匹配就行 | `regex_search(" abc ", regex("\\w+"))` → true |
| `regex_replace` | **查找并替换** | `regex_replace("a1b2", regex("\\d"), "X")` → "aXbX" |

这里用 `regex_match` 是因为请求行必须严格符合 `方法 路径 HTTP/版本` 的格式。

### 知识点3：URL 编码解码

**为什么要编码？**

URL 中有些字符有特殊含义：
- `?` 分隔路径和参数
- `&` 分隔多个参数
- `=` 分隔键和值
- 空格和中文不是 ASCII 合法字符

如果你要在参数值里传这些特殊字符，就得编码：

```
原始:          username=张三&msg=hello world
URL编码后:     username=%E5%BC%A0%E4%B8%89&msg=hello%20world
               中文 "张三" → %E5%BC%A0%E4%B8%89
               空格 " "    → %20
```

**解码规则**：`%` 后面跟两个十六进制数字，表示一个字节。

```
%20 → 0x20 = 32  → 空格 ' '
%2F → 0x2F = 47  → '/'
%41 → 0x41 = 65  → 'A'
```

**解码算法**：

```
遍历字符串:
  if  当前字符 == '%'  → ConverHex(后两个字符) → 拼成原始字节
  elif 当前字符 == '+'  → 转为空格
  else                 → 保持原样
```

### 知识点4：`strstr()` —— C 字符串查找

```cpp
#include <cstring>

const char* strstr(const char* haystack, const char* needle);
//                 在大海（haystack）里找针（needle）
//                 找到 → 返回指向第一次出现位置的指针
//                 找不到 → 返回 nullptr
```

`parse()` 中用它找 `\r\n`：

```cpp
const char* lineBegin = buff.Peek();          // haystack 起点
const char* lineEnd = strstr(lineBegin, "\r\n"); // 找行尾

if (lineEnd != nullptr) {
    // 找到了！切出 lineBegin 到 lineEnd 之间的内容（不含 \r\n）
    std::string line(lineBegin, lineEnd - lineBegin);
}
```

### 知识点5：`snprintf()` —— 安全的格式化字符串

```cpp
#include <cstdio>

// 不安全: 如果结果超过256字节 → 栈溢出！
sprintf(order, "SELECT ... WHERE username='%s'", name.c_str());

// 安全: 最多写 256 字节，超出的截断
snprintf(order, 256, "SELECT ... WHERE username='%s'", name.c_str());
```

### 知识点6：`mysql_query` / `mysql_store_result` / `mysql_fetch_row`

```cpp
// ① 执行 SQL
int mysql_query(MYSQL* mysql, const char* query);
//    返回 0 = 成功，非0 = 错误

// ② 获取完整结果集（存在客户端内存里）
MYSQL_RES* mysql_store_result(MYSQL* mysql);

// ③ 逐行读取结果
MYSQL_ROW mysql_fetch_row(MYSQL_RES* result);
//    MYSQL_ROW 是 char**，row[i] 是第 i 列的字符串
//    没有更多行时返回 nullptr
```

**完整用法**：

```cpp
mysql_query(sql, "SELECT username, password FROM user WHERE id=1");
MYSQL_RES* res = mysql_store_result(sql);

MYSQL_ROW row;
while ((row = mysql_fetch_row(res))) {
    printf("user: %s, pwd: %s\n", row[0], row[1]);
    // row[0] = 第1列, row[1] = 第2列
}
```

---

## 六、完整数据流

```
Buffer 里的原始数据:
  "GET /index.html HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"

    ↓ parse() 开始

═══════════════════════════════════════════
第1次循环:
  lineBegin → "GET /index.html HTTP/1.1\r\n..."
  lineEnd   → 第一个 \r\n 的位置
  line = "GET /index.html HTTP/1.1"
  state_ = REQUEST_LINE → ParseRequestLine_()
    → method_="GET", path_="/index.html", version_="1.1"
    → ParsePath_(): path_ 不变（不是 "/"）
    → state_ 变为 HEADERS
  buff.Retrieve(行长度+2) → 消费了这一行

═══════════════════════════════════════════
第2次循环:
  lineBegin → "Host: localhost\r\n..."
  lineEnd   → 下一个 \r\n
  line = "Host: localhost"
  state_ = HEADERS → 非空行 → ParseHeader_()
    → header_["Host"] = "localhost"
  buff.Retrieve(行长度+2)

═══════════════════════════════════════════
第3次循环:
  lineBegin → "Connection: keep-alive\r\n..."
  lineEnd   → 下一个 \r\n
  line = "Connection: keep-alive"
  state_ = HEADERS → 非空行 → ParseHeader_()
    → header_["Connection"] = "keep-alive"
  buff.Retrieve(行长度+2)

═══════════════════════════════════════════
第4次循环:
  lineBegin → "\r\n"  (只剩空行)
  lineEnd   → 指向 \r\n
  line = ""  (空字符串！)
  state_ = HEADERS → 空行！
    → method_="GET"，没有 Content-Length → state_ = FINISH
  buff.Retrieve(2) → 消费掉最后的 \r\n

═══════════════════════════════════════════
  while 循环结束（没有更多 \r\n 了）
  return state_ == FINISH → true ✅

解析结果:
  method_  = "GET"
  path_    = "/index.html"
  version_ = "1.1"
  header_  = {"Host": "localhost", "Connection": "keep-alive"}
  body_    = ""
  post_    = {}
```

### POST 请求的流程有什么不同？

```
"POST /login HTTP/1.1\r\nContent-Length: 29\r\nContent-Type: application/x-www-form-urlencoded\r\n\r\nusername=admin&password=123"

第1次循环: REQUEST_LINE → method_="POST", path_="/login" → state_=HEADERS
第2次循环: HEADERS → header_["Content-Length"]="29"
第3次循环: HEADERS → header_["Content-Type"]="application/x-www-form-urlencoded"
第4次循环: HEADERS → 空行 → method_="POST" 且有 Content-Length → state_=BODY
第5次循环: BODY → ParseBody_("username=admin&password=123")
              → body_ = "username=admin&password=123"
              → ParsePost_() → ParseFromUrlencoded_()
                → post_["username"] = "admin"
                → post_["password"] = "123"
              → state_=FINISH ✅
```

---

## 七、需要掌握的程度

1. HTTP 请求的三段结构是什么？`\r\n` 和空行各自的作用？
2. 状态机有几个状态？每个状态的转换条件是什么？
3. `parse()` 的 while 循环什么时候退出？退出时 return 什么？
4. `ParseRequestLine_()` 的正则表达式每一部分代表什么？
5. `ParseHeader_()` 的正则表达式每一部分代表什么？
6. POST 和 GET 的解析流程有什么不同？
7. URL 编码是什么？`%20`、`%2F` 分别代表什么？
8. `ParseFromUrlencoded_()` 做了哪几步操作？
9. `UserVerify()` 登录和注册的处理有什么区别？
10. 为什么数据分片到达还能正确解析？

---

## 八、练习任务

| 步骤 | 任务 | 说明 |
|------|------|------|
| 1 | 精读 `code/http/httprequest.h` | 理解每个函数的职责和状态转换 |
| 2 | 参考第5课的 raii 用法，复习 `SqlConnRAII` | `UserVerify` 要用连接池 |
| 3 | **创建 `code/http/httprequest.cpp`** | 实现所有成员函数 |
| 4 | 编译通过 | `g++ -std=c++14 -c code/http/httprequest.cpp` |

### 实现顺序建议

```
① Init()                    — 最简单，重置所有成员变量
② ConverHex()               — 独立的工具函数
③ ParseRequestLine_()       — 正则 + 调 ParsePath_
④ ParsePath_()              — 默认页处理
⑤ ParseHeader_()            — 正则解析 Key: Value
⑥ ParseFromUrlencoded_()    — URL 解码 + 按 & 和 = 拆分
⑦ ParseBody_() / ParsePost_() — POST 请求体处理
⑧ UserVerify()              — 数据库查询（需要链接 MySQL）
⑨ parse()                   — 主入口，串联所有状态
⑩ 各种 getter 函数          — path(), method(), IsKeepAlive() 等
```
