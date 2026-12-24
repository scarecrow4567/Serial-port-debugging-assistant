# ============================================================
# 橙火串口调试助手 · 自动化自测工程
# ============================================================
# 本工程只用于测试，不参与主程序构建。
# 用法（详见 README）：
#   qmake tests.pro && mingw32-make
#   ./urat_selftest                              # 无硬件也能跑：逻辑 + 界面 + 异常路径
#   ./urat_selftest --loopback --port-a=COM3 --port-b=COM4   # 虚拟串口对 / 两台真实串口
#   ./urat_selftest --loopback --port-a=COM3                # 单口自环（TX-RX 短接）

QT += core gui widgets serialport charts testlib
CONFIG += c++17 console
CONFIG -= app_bundle
TEMPLATE = app
TARGET = urat_selftest

INCLUDEPATH += ..

SOURCES += \
    main_test.cpp \
    ../serialportmanager.cpp \
    ../widget.cpp \
    ../waveformwidget.cpp

HEADERS += \
    ../serialportmanager.h \
    ../widget.h \
    ../waveformwidget.h

FORMS += \
    ../widget.ui
