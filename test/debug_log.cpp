#include "../code/log/log.h"

int main() {
    // 初始化日志：异步模式，level=1, 路径=tmplog, 队列容量=100
    Log::Instance()->init(1, "./tmplog", ".log", 100);

    // 这两行就是我们要调试的
    LOG_INFO("服务器启动，端口 %d", 8080);
    LOG_ERROR("文件 %s 不存在", "/images/logo.png");

    return 0;
}
