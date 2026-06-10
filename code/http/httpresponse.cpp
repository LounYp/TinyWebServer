#include "httpresponse.h"

using namespace std;

const unordered_map<string, string> HttpResponse::SUFFIX_TYPE = {
    {".html",  "text/html"},
    {".css",   "text/css"},
    {".js",    "text/javascript"},
    {".jpg",   "image/jpeg"},
    {".jpeg",  "image/jpeg"},
    {".png",   "image/png"},
    {".gif",   "image/gif"},
    {".svg",   "image/svg+xml"},
    {".ico",   "image/x-icon"},
    {".mp3",   "audio/mp3"},
    {".mp4",   "video/mp4"},
    {".pdf",   "application/pdf"},
    {".json",  "application/json"},
    {".xml",   "text/xml"},
    {".txt",   "text/plain"},
    {"default","text/plain"},
};

const unordered_map<int, string> HttpResponse::CODE_STATUS = {
    {200, "OK"},
    {400, "Bad Request"},
    {403, "Forbidden"},
    {404, "Not Found"},
};

const unordered_map<int, string> HttpResponse::CODE_PATH = {
    {400, "/400.html"},
    {403, "/403.html"},
    {404, "/404.html"},
};

HttpResponse::HttpResponse() {
    code_ = -1;
    path_.clear();
    srcDir_.clear();
    isKeepAlive_ = false;
    mmFile_ = nullptr;
    memset(&mmFileStat_, 0, sizeof(mmFileStat_));
}

HttpResponse::~HttpResponse() {
    UnmapFile();
}

void HttpResponse::Init(const string& srcDir, string& path,
                        bool isKeepAlive, int code) {
    if (mmFile_) UnmapFile();
    code_ = code;
    isKeepAlive_ = isKeepAlive;
    path_ = path;
    srcDir_ = srcDir;
    mmFile_ = nullptr;
}

// ---- 主函数：生成响应 ----

void HttpResponse::MakeResponse(Buffer& buff) {
    // ① stat 检查文件
    if (stat((srcDir_ + path_).data(), &mmFileStat_) < 0) {
        code_ = 404;
    } else if (mmFileStat_.st_mode & S_IFDIR) {
        code_ = 400;
    } else if (!(mmFileStat_.st_mode & S_IROTH)) {
        code_ = 403;
    } else if (code_ == -1) {
        code_ = 200;
    }

    // ② 错误页面
    ErrorHtml_();

    // ③④⑤ 拼响应的三部分
    AddStateLine_(buff);
    AddHeader_(buff);
    AddContent_(buff);
}

// ---- 状态行 ----

void HttpResponse::AddStateLine_(Buffer& buff) {
    string status = CODE_STATUS.count(code_) ? CODE_STATUS.at(code_) : "";
    buff.Append("HTTP/1.1 " + to_string(code_) + " " + status + "\r\n");
}
// 结果: "HTTP/1.1 200 OK\r\n"

// ---- 响应头 ----

void HttpResponse::AddHeader_(Buffer& buff) {
    buff.Append("Connection: ");
    buff.Append(isKeepAlive_ ? "keep-alive\r\n" : "close\r\n");
    buff.Append("Content-Type: " + GetFileType_() + "\r\n");
}
// 结果: "Connection: keep-alive\r\nContent-Type: text/html\r\n"

// ---- 响应体（mmap） ----

void HttpResponse::AddContent_(Buffer& buff) {
    // 打开文件
    int srcFd = open((srcDir_ + path_).data(), O_RDONLY);
    if (srcFd < 0) {
        ErrorContent(buff, "File not found");
        return;
    }

    // 把文件映射到内存——mmap 让用户态直接访问内核页缓存
    void* addr = mmap(0, mmFileStat_.st_size, PROT_READ, MAP_PRIVATE, srcFd, 0);
    close(srcFd);

    if (addr == MAP_FAILED) {
        ErrorContent(buff, "File mmap error");
        return;
    }

    mmFile_ = (char*)addr;

    // Content-Length + 空行（文件内容通过 mmFile_ 发送，不拷贝进 buffer）
    buff.Append("Content-Length: " + to_string(mmFileStat_.st_size) + "\r\n\r\n");
}

// ---- 错误页面生成 ----

void HttpResponse::ErrorHtml_() {
    if (code_ == 200) return;

    // 如果配置了对应的错误页面路径，跳转到那个文件
    if (CODE_PATH.count(code_)) {
        path_ = CODE_PATH.at(code_);
        // 重新 stat 错误页面文件
        stat((srcDir_ + path_).data(), &mmFileStat_);
    }
}

void HttpResponse::ErrorContent(Buffer& buff, string message) {
    string body = "<html><body><h1>" + to_string(code_) + " "
                + message + "</h1></body></html>";

    buff.Append("Content-Length: " + to_string(body.size()) + "\r\n\r\n");
    buff.Append(body);
}

// ---- MIME 类型 ----

string HttpResponse::GetFileType_() {
    auto idx = path_.find_last_of('.');
    if (idx == string::npos) {
        return SUFFIX_TYPE.at("default");
    }
    string suffix = path_.substr(idx);
    return SUFFIX_TYPE.count(suffix)
               ? SUFFIX_TYPE.at(suffix)
               : SUFFIX_TYPE.at("default");
}

// ---- mmap 资源释放 ----

void HttpResponse::UnmapFile() {
    if (mmFile_) {
        munmap(mmFile_, mmFileStat_.st_size);
        mmFile_ = nullptr;
    }
}

char* HttpResponse::File() {
    return mmFile_;
}

size_t HttpResponse::FileLen() const {
    return mmFileStat_.st_size;
}
