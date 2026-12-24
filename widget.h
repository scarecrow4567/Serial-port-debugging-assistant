#ifndef WIDGET_H                                     // 头文件保护宏：防止重复包含
#define WIDGET_H                                     // 定义保护宏

#include <QWidget>                                   // QWidget：主窗口基类
#include "serialportmanager.h"                       // 串口设备层封装类（含 Config 结构体与串口枚举）

QT_BEGIN_NAMESPACE                                   // Qt 命名空间开始（uic 生成代码的固定写法）
namespace Ui { class Widget; }                       // 前置声明 uic 由 widget.ui 生成的界面类
QT_END_NAMESPACE                                     // Qt 命名空间结束

class QTimer;                                        // 前置声明：自动循环发送定时器
class WaveformWidget;                                // 前置声明：实时波形控件
class QCloseEvent;                                   // 前置声明：窗口关闭事件

/*
 * Widget —— 界面层（重构后只做三件事）
 * ①把界面控件状态翻译成串口配置/发送字节；②把设备层信号翻译成界面显示；
 * ③管理循环发送定时器。所有串口底层操作都在 SerialPortManager 中。
 */
class Widget : public QWidget                        // 主窗口类
{
    Q_OBJECT                                         // 启用信号槽与 connectSlotsByName 自动连接

public:
    explicit Widget(QWidget *parent = nullptr);      // 构造：初始化界面、设备层、波形页，并扫描一次串口
    ~Widget() override;                              // 析构：释放 ui

protected:
    void closeEvent(QCloseEvent *event) override;    // 窗口关闭时确保串口被关闭，避免端口句柄残留

private slots:
    /* 以下 on_控件名_信号名 形式的槽由 setupUi 的 connectSlotsByName 自动连接 */
    void on_pushButton_clicked();                    // "打开串口/关闭串口"按钮
    void on_pushButton_refresh_clicked();            // "刷新端口"按钮（新增）
    void on_pushButton_2_clicked();                  // "发送数据"按钮（也被循环发送定时器复用）
    void on_pushButton_4_clicked();                  // "保存到文件"按钮
    void on_clear_input_btn_clicked();               // "清空接收区"按钮
    void on_radioButton_clicked();                   // 接收设置：ASCII
    void on_radioButton_2_clicked();                 // 接收设置：HEX
    void on_radioButton_3_clicked();                 // 发送设置：ASCII
    void on_radioButton_4_clicked();                 // 发送设置：HEX
    void on_checkBox_toggled(bool checked);          // 停止显示
    void on_checkBox_2_toggled(bool checked);        // 日志模式（毫秒时间戳开关）
    void on_checkBox_3_toggled(bool checked);        // 发送新行（追加 \r\n，本次实现）
    void on_checkBox_4_toggled(bool checked);        // 自动循环发送开关

    /* 自定义槽：与设备层信号对接 */
    void onDataReceived(const QByteArray &data);     // 收到数据：波形解析 + 接收区显示
    void onPortRuntimeError(const QString &message); // 运行中串口异常（如拔出）：弹窗并复位界面

private:
    void refreshPorts();                             // 枚举串口并填充下拉框（保留原选择）
    void setPortUiState(bool opened);                // 统一切换"已打开/已关闭"两套控件状态
    SerialPortManager::Config currentConfig() const; // 从下拉框读取当前串口配置
    void stopAutoSendIfNeeded();                     // 弹窗类错误前停掉循环发送，避免弹窗轰炸

    Ui::Widget *ui = nullptr;                        // uic 生成的界面对象
    SerialPortManager *m_serial = nullptr;           // 串口设备层（this 为父对象，自动释放）
    WaveformWidget *m_waveform = nullptr;            // 实时波形页
    QTimer *m_autoSendTimer = nullptr;               // 循环发送定时器（替代原 3 个定时器中的 2 个）

    bool m_recvHex     = false;                      // 接收显示格式：false=ASCII，true=HEX
    bool m_sendHex     = false;                      // 发送格式：false=ASCII，true=HEX
    bool m_stopDisplay = false;                      // 停止显示开关（数据仍进波形，只是不刷接收区）
    bool m_timestamp   = false;                      // 日志模式：接收前追加毫秒级时间戳
    bool m_sendNewLine = false;                      // 发送新行：ASCII 发送末尾追加 \r\n
};

#endif // WIDGET_H                                   // 头文件保护宏结束