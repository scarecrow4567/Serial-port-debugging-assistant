#include "widget.h"                                  // 主窗口类
#include <QApplication>                              // Qt 应用程序类：管理事件循环与全局设置
#include <QIcon>                                     // 图标类：设置窗口/任务栏图标

int main(int argc, char *argv[])                     // 程序入口
{
    /* Qt6 迁移修复：原此处有
     *   QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
     * Qt6 起高分屏缩放默认开启，该属性已废弃（编译警告 + 运行时无效），整行删除。 */
    QCoreApplication::setAttribute(Qt::AA_UseSoftwareOpenGL); // Qt6 仍有效：无独显/虚拟机环境用软件渲染，保证界面与波形正常绘制

    QApplication a(argc, argv);                      // 创建应用对象，接管命令行参数与事件循环

    /* 组织名与应用名：QStandardPaths::AppDataLocation（快捷指令文件）依赖这两个名字，
     * 必须在创建主窗口之前设置好。 */
    QCoreApplication::setOrganizationName(QStringLiteral("OrangeFire"));              // 组织名
    QCoreApplication::setApplicationName(QStringLiteral("OrangeFireSerialAssistant")); // 应用名

    a.setWindowIcon(QIcon(QStringLiteral(":/1.ico"))); // 窗口/任务栏图标（来自 resources.qrc）

    Widget w;                                        // 创建主窗口（构造内已完成串口扫描与信号连接）
    w.show();                                        // 显示主窗口
    return a.exec();                                 // 进入事件循环，直到窗口关闭才返回
}
