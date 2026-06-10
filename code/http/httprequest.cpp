#include "httprequest.h"

using namespace std;

const unordered_set<string> HttpRequest::DEFAULT_HTML = {
    "/index",
    "/login",
    "/register",
    "/welcome",
    "/video",
    "/picture",
};

const unordered_map<string, int> HttpRequest::DEFAULT_HTML_TAG = {
    {"/login.html", 0},
    {"/register.html", 1},
};

void HttpRequest::Init() {
    state_ = REQUEST_LINE;
    method_.clear();
    path_.clear();
    version_.clear();
    body_.clear();
    header_.clear();
    post_.clear();
}

// ---- 状态机主入口 ----

bool HttpRequest::parse(Buffer& buff) {
    if (buff.ReadableBytes() == 0) return false;

    const char* lineEnd = nullptr;
    const char* lineBegin = buff.Peek();

    while ((lineEnd = strstr(lineBegin, "\r\n")) != nullptr) {
        string line(lineBegin, lineEnd - lineBegin);

        switch (state_) {
        case REQUEST_LINE:
            if (!ParseRequestLine_(line)) return false;
            state_ = HEADERS;
            break;

        case HEADERS:
            if (line.empty()) {
                if (method_ == "POST" && header_.count("Content-Length")) {
                    state_ = BODY;
                } else {
                    state_ = FINISH;
                }
            } else {
                ParseHeader_(line);
            }
            break;

        case BODY:
            ParseBody_(line);
            state_ = FINISH;
            break;

        case FINISH:
            break;
        }

        buff.Retrieve(lineEnd - buff.Peek() + 2);
        lineBegin = buff.Peek();
    }
    return state_ == FINISH;
}

// ---- 请求行解析 ----

bool HttpRequest::ParseRequestLine_(const string& line) {
    regex pattern("^([^ ]*) ([^ ]*) HTTP/([^ ]*)$");
    smatch match;

    if (regex_match(line, match, pattern)) {
        method_  = match[1];
        path_    = match[2];
        version_ = match[3];
        ParsePath_();
        return true;
    }
    return false;
}

// ---- 路径处理 ----

void HttpRequest::ParsePath_() {
    if (path_ == "/") {
        path_ = "/index.html";
        return;
    }

    // 检查是否有默认页面后缀映射
    for (auto& item : DEFAULT_HTML) {
        if (path_ == item) {
            path_ += ".html";
            return;
        }
    }
}

// ---- 请求头解析 ----

void HttpRequest::ParseHeader_(const string& line) {
    regex pattern("^([^:]*): ?(.*)$");
    smatch match;

    if (regex_match(line, match, pattern)) {
        header_[match[1]] = match[2];
    }
}

// ---- 请求体解析 ----

void HttpRequest::ParseBody_(const string& line) {
    body_ = line;
    ParsePost_();
}

void HttpRequest::ParsePost_() {
    if (method_ == "POST" &&
        header_["Content-Type"] == "application/x-www-form-urlencoded") {
        ParseFromUrlencoded_();
        // 登录或注册
        if (DEFAULT_HTML_TAG.count(path_)) {
            int tag = DEFAULT_HTML_TAG.find(path_)->second;
            bool isLogin = (tag == 0);
            if (UserVerify(post_["username"], post_["password"], isLogin)) {
                path_ = "/welcome.html";
            } else {
                path_ = "/error.html";
            }
        }
    }
}

// ---- 16进制转10进制 ----

int HttpRequest::ConverHex(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

// ---- URL 编码解码 ----

void HttpRequest::ParseFromUrlencoded_() {
    if (body_.empty()) return;

    string key, value;
    int pos = 0;

    // 按 & 拆分键值对，再按 = 拆分 key 和 value
    while (pos < (int)body_.size()) {
        // 找 key 的结尾（=）
        size_t eqPos = body_.find('=', pos);
        if (eqPos == string::npos) break;
        key = body_.substr(pos, eqPos - pos);

        // 找 value 的结尾（&）
        pos = eqPos + 1;
        size_t ampPos = body_.find('&', pos);
        if (ampPos == string::npos) {
            value = body_.substr(pos);
            pos = body_.size();
        } else {
            value = body_.substr(pos, ampPos - pos);
            pos = ampPos + 1;
        }

        // URL 解码
        string decoded;
        for (size_t i = 0; i < value.size(); i++) {
            if (value[i] == '%' && i + 2 < value.size()) {
                int hi = ConverHex(value[i + 1]);
                int lo = ConverHex(value[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    decoded += (char)(hi * 16 + lo);
                    i += 2;
                } else {
                    decoded += value[i];
                }
            } else if (value[i] == '+') {
                decoded += ' ';
            } else {
                decoded += value[i];
            }
        }

        post_[key] = decoded;
    }
}

// ---- 用户验证 ----

bool HttpRequest::UserVerify(const string& name, const string& pwd, bool isLogin) {
    if (name.empty() || pwd.empty()) return false;

    MYSQL* sql = nullptr;
    SqlConnRAII raii(&sql, SqlConnPool::Instance());

    char order[256] = {0};

    if (isLogin) {
        // 登录：查数据库验证密码
        snprintf(order, 256,
                 "SELECT username, password FROM user WHERE username='%s' LIMIT 1",
                 name.c_str());
        if (mysql_query(sql, order)) return false;

        MYSQL_RES* res = mysql_store_result(sql);
        MYSQL_ROW row = mysql_fetch_row(res);
        bool ok = (row && pwd == row[1]);
        mysql_free_result(res);
        return ok;
    } else {
        // 注册：用户名不存在就插入
        snprintf(order, 256,
                 "SELECT username FROM user WHERE username='%s' LIMIT 1",
                 name.c_str());
        if (mysql_query(sql, order)) return false;

        MYSQL_RES* res = mysql_store_result(sql);
        if (!mysql_fetch_row(res)) {
            mysql_free_result(res);
            snprintf(order, 256,
                     "INSERT INTO user(username, password) VALUES('%s','%s')",
                     name.c_str(), pwd.c_str());
            return !mysql_query(sql, order);
        }
        mysql_free_result(res);
    }
    return false;
}

// ---- 查询方法 ----

string HttpRequest::path() const { return path_; }
string& HttpRequest::path() { return path_; }
string HttpRequest::method() const { return method_; }
string HttpRequest::version() const { return version_; }

string HttpRequest::GetPost(const string& key) const {
    auto it = post_.find(key);
    return (it != post_.end()) ? it->second : "";
}

string HttpRequest::GetPost(const char* key) const {
    return GetPost(string(key));
}

bool HttpRequest::IsKeepAlive() const {
    auto it = header_.find("Connection");
    if (it != header_.end()) {
        return it->second == "keep-alive" && version_ == "1.1";
    }
    return version_ == "1.1";  // HTTP/1.1 默认长连接
}
