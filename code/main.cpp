#include "server/webserver.h"
#include <signal.h>

static bool isRunning = true;

void SignalHandler(int sig) {
    isRunning = false;
}

int main(int argc, char* argv[]) {
    // 默认参数
    int port        = 8080;
    int trigMode    = 3;        // ET + ET
    int timeoutMS   = 60000;    // 60 秒超时
    bool openLog    = true;
    int logLevel    = 0;        // DEBUG
    int logQueSize  = 1024;     // 异步日志队列大小
    int threadNum   = 8;
    int sqlPort     = 3306;
    const char* sqlUser = "root";
    const char* sqlPwd  = "123456";
    const char* dbName = "webserver";
    int connPoolNum = 10;

    // 命令行参数覆盖
    if (argc >= 2)  port        = atoi(argv[1]);
    if (argc >= 3)  trigMode    = atoi(argv[2]);
    if (argc >= 4)  timeoutMS   = atoi(argv[3]);
    if (argc >= 5)  openLog     = atoi(argv[4]);
    if (argc >= 6)  logLevel    = atoi(argv[5]);
    if (argc >= 7)  logQueSize  = atoi(argv[6]);
    if (argc >= 8)  threadNum   = atoi(argv[7]);
    if (argc >= 9)  sqlPort     = atoi(argv[8]);
    if (argc >= 10) sqlUser     = argv[9];
    if (argc >= 11) sqlPwd      = argv[10];
    if (argc >= 12) dbName      = argv[11];
    if (argc >= 13) connPoolNum = atoi(argv[12]);

    // 注册信号处理：Ctrl+C 优雅退出
    signal(SIGINT, SignalHandler);
    signal(SIGTERM, SignalHandler);

    WebServer server(port, trigMode, timeoutMS,
                     sqlPort, sqlUser, sqlPwd, dbName, connPoolNum,
                     threadNum, openLog, logLevel, logQueSize);

    server.Start();
    return 0;
}
