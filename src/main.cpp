#include "ui/MainWindow.h"
#include <QApplication>

/**
 * @brief 应用程序主入口函数
 * @param argc 命令行参数个数
 * @param argv 命令行参数字符串数组
 * @return 应用程序退出码（0 表示正常退出）
 * @note 初始化 QApplication、设置应用元数据并显示主窗口 MainWindow
 */
int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("A9CameraClient"));
    app.setOrganizationName(QStringLiteral("A9LocalTools"));

    MainWindow w;
    w.show();
    return app.exec();
}
