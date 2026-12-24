# ============================================================
# 橙火串口调试助手（OrangeFire Serial Assistant）
# 工业串口调试上位机 · Qt 6 / C++17
# ============================================================

QT += core gui serialport charts
# core/gui：Qt 基础模块；serialport：串口通信模块；charts：实时波形模块

greaterThan(QT_MAJOR_VERSION, 4): QT += widgets
# Qt5/Qt6 中窗口控件独立为 widgets 模块，需显式引入

CONFIG += c++17
# 使用 C++17 标准（原 c++11 升级，支持类内 constexpr 等现代特性）

DEFINES += QT_DEPRECATED_WARNINGS
# 使用已废弃 API 时输出编译警告，便于持续跟进 Qt 版本迁移

TARGET = OrangeFireSerialAssistant
# 项目标识：生成的可执行文件名（原默认 URAT，改为自定义品牌名）

TEMPLATE = app
# 工程类型：应用程序

SOURCES += \
    main.cpp \
    widget.cpp \
    serialportmanager.cpp \
    waveformwidget.cpp
# 源文件：入口 / 界面层 / 串口设备层 / 实时波形

HEADERS += \
    widget.h \
    serialportmanager.h \
    waveformwidget.h
# 头文件：与源文件一一对应

FORMS += \
    widget.ui
# Qt Designer 界面文件

RESOURCES += \
    resources.qrc
# 资源文件：把 1.ico 编译进可执行文件，运行时用 ":/1.ico" 取窗口图标

RC_ICONS = 1.ico
# Windows 可执行文件图标（与上面的 qrc 是两回事：一个给 exe，一个给运行时窗口）

# 自动化自测工程（独立工程，不参与主程序构建）：
#   cd tests && qmake tests.pro && mingw32-make && ./urat_selftest
# 详见 README 的“自动化测试”一节。

# Default rules for deployment.
qnx: target.path = /tmp/$${TARGET}/bin
else: unix:!android: target.path = /opt/$${TARGET}/bin
!isEmpty(target.path): INSTALLS += target
