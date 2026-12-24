#ifndef WIDGET_H                                     // 头文件保护宏：防止重复包含
#define WIDGET_H                                     // 定义保护宏

#include <QWidget>                                   // QWidget：主窗口基类
#include <QByteArray>                                // QByteArray：串口收发字节缓冲
#include <QDateTime>                                 // QDateTime：日志记录的时间戳
#include <QList>                                     // QList：日志记录容器
#include <QStringList>                               // QStringList：端口名列表
#include "serialportmanager.h"                       // 串口设备层封装类（含 Config 结构体与串口枚举）

QT_BEGIN_NAMESPACE                                   // Qt 命名空间开始（uic 生成代码的固定写法）
namespace Ui { class Widget; }                       // 前置声明 uic 由 widget.ui 生成的界面类
QT_END_NAMESPACE                                     // Qt 命名空间结束

class QTimer;                                        // 前置声明：定时器（循环发送/端口扫描/显示刷新）
class QCloseEvent;                                   // 前置声明：窗口关闭事件
class QListWidgetItem;                               // 前置声明：快捷指令列表项
class WaveformWidget;                                // 前置声明：实时波形控件

/*
 * Widget —— 界面层
 * 职责只有三件事：
 *   ① 把界面控件状态翻译成串口配置 / 待发送字节；
 *   ② 把设备层信号翻译成界面显示（接收区、计数、状态栏）；
 *   ③ 管理定时器（循环发送、端口扫描、显示批量刷新）。
 * 所有串口底层操作都在 SerialPortManager 中，界面层不直接碰 QSerialPort。
 */
class Widget : public QWidget                        // 主窗口类
{
    Q_OBJECT                                         // 启用信号槽与 connectSlotsByName 自动连接

public:
    explicit Widget(QWidget *parent = nullptr);      // 构造：初始化界面、设备层、波形页、快捷指令，并扫描一次串口
    ~Widget() override;                              // 析构：释放 ui

    /* ============================================================
     * 以下接口特意公开，目的有两个：
     *   1) 自动化测试（tests/）可以在没有真实串口的情况下直接验证这些逻辑；
     *   2) 外部代码（如后续的 Modbus 模块）可以复用这些能力。
     * 正常使用软件时用不到它们。
     * ============================================================ */
    SerialPortManager::Config currentConfig() const;             // 从下拉框读取当前串口配置
    bool buildSendPayload(const QString &text, QByteArray *payload,
                          QString *echo, QString *error) const;  // 把输入框文本翻译成"要发的字节"；失败时 error 说明原因
    bool updatePortCombo(const QStringList &portNames);          // 用给定端口名列表刷新下拉框；返回是否发生了重建
    void flushDisplay();                                         // 立即把缓存的显示文本刷进接收区（平时由定时器驱动）
    bool exportLogToText(const QString &path, QString *error) const; // 把会话日志导出为 txt
    bool exportLogToCsv(const QString &path, QString *error) const;  // 把会话日志导出为 CSV
    bool saveQuickCommands(const QString &path, QString *error) const;// 把快捷指令保存到 JSON 文件
    bool loadQuickCommands(const QString &path, QString *error);     // 从 JSON 文件载入快捷指令
    qint64 receivedBytes() const;                                // 已接收字节数
    qint64 sentBytes() const;                                    // 已发送字节数
    int logRecordCount() const;                                  // 当前内存里的日志记录条数

protected:
    void closeEvent(QCloseEvent *event) override;    // 窗口关闭时确保串口被关闭，避免端口句柄残留

private slots:
    /* 以下 on_控件名_信号名 形式的槽由 setupUi 的 connectSlotsByName 自动连接，
     * 控件名必须与 widget.ui 里的 objectName 完全一致。 */
    void on_pushButton_clicked();                    // "打开串口/关闭串口"按钮
    void on_pushButton_refresh_clicked();            // "刷新端口"按钮
    void on_pushButton_2_clicked();                  // "发送数据"按钮（也被循环发送定时器复用）
    void on_pushButton_4_clicked();                  // "保存日志"按钮
    void on_pushButton_csv_clicked();                // "导出CSV"按钮
    void on_pushButton_clearSend_clicked();          // "清空发送区"按钮
    void on_pushButton_resetCount_clicked();         // "清零计数"按钮
    void on_clear_input_btn_clicked();               // "清空接收区"按钮
    void on_radioButton_toggled(bool checked);       // 接收设置：ASCII
    void on_radioButton_2_toggled(bool checked);     // 接收设置：HEX
    void on_radioButton_3_toggled(bool checked);     // 发送设置：ASCII
    void on_radioButton_4_toggled(bool checked);     // 发送设置：HEX
    void on_checkBox_toggled(bool checked);          // 停止显示
    void on_checkBox_2_toggled(bool checked);        // 日志模式（毫秒时间戳开关）
    void on_checkBox_3_toggled(bool checked);        // 发送新行
    void on_checkBox_4_toggled(bool checked);        // 自动发送开关
    void on_checkBox_5_toggled(bool checked);        // 自动滚动开关
    void on_pushButton_quickAdd_clicked();           // 快捷指令：添加当前输入
    void on_pushButton_quickDel_clicked();           // 快捷指令：删除选中
    void on_pushButton_quickClear_clicked();         // 快捷指令：清空全部
    void on_quickList_itemDoubleClicked(QListWidgetItem *item); // 快捷指令：双击立即发送

    /* 自定义槽：与设备层信号对接（手动 connect，不走自动连接） */
    void onDataReceived(const QByteArray &data);     // 收到数据：计数 + 日志 + 波形 + 接收区显示
    void onPortRuntimeError(const QString &message); // 运行中串口致命异常（如拔出）：弹窗并复位界面
    void onPortWarning(const QString &message);      // 运行中非致命异常：只在状态栏提示

private:
    /* 一条会话日志记录：时间 + 方向 + 原始字节。导出 txt/CSV 时用它重新渲染，
     * 这样即使接收区被"清空"，日志数据也不会丢。 */
    struct LogRecord {
        QDateTime time;                              // 记录时间
        bool isTx = false;                           // true=发送，false=接收
        QByteArray data;                             // 原始字节
    };

    /* ---------- 内部辅助函数 ---------- */
    void refreshPorts();                             // 枚举串口并刷新下拉框（打开期间不刷新）
    void setPortUiState(bool opened);                // 统一切换"已打开/已关闭"两套控件状态
    void stopAutoSendIfNeeded();                     // 出现错误时停掉循环发送，避免弹窗轰炸
    void sendText(const QString &text);              // 发送流程：校验 → 组包 → 写串口 → 计数/记录
    void appendRecord(bool isTx, const QByteArray &data); // 追加一条日志记录并做容量裁剪
    void trimRecords();                              // 日志记录超限时丢弃最旧的记录
    void appendDisplayText(const QString &text);     // 把文本放进显示缓存（不直接刷 UI）
    void processReceiveBuffer(bool force);           // 把接收缓存转成显示文本
    QString formatHexChunk(const QByteArray &data);  // 字节 → "AA BB ..."，每 16 字节换行
    void updateCountersUi();                         // 刷新接收/发送字节数标签
    void updateStatusLabel();                        // 刷新连接状态标签
    void showStatusMessage(const QString &message);  // 在状态栏显示一条临时提示
    QString formatRecordLine(const LogRecord &record, bool hex) const; // 一条记录 → txt 的一行
    static QString csvField(const QString &text);    // CSV 字段转义
    QString quickCommandsPath() const;               // 快捷指令 JSON 的默认保存路径
    void refreshQuickListUi();                       // 重新载入快捷指令列表
    static int incompleteGbkTail(const QByteArray &buffer); // 缓存末尾"不完整的 GBK 字符"字节数

    /* ---------- 成员变量（全部在声明处给出初值，避免未初始化） ---------- */
    Ui::Widget *ui = nullptr;                        // uic 生成的界面对象
    SerialPortManager *m_serial = nullptr;           // 串口设备层（this 为父对象，自动释放）
    WaveformWidget *m_waveform = nullptr;            // 实时波形页
    QTimer *m_autoSendTimer = nullptr;               // 循环发送定时器
    QTimer *m_portScanTimer = nullptr;               // 端口扫描定时器（1 秒一次）
    QTimer *m_flushTimer = nullptr;                  // 显示批量刷新定时器（50 毫秒一次）
    QTimer *m_statusTimer = nullptr;                 // 状态栏提示自动清除定时器

    bool m_recvHex     = false;                      // 接收显示格式：false=ASCII，true=HEX
    bool m_sendHex     = false;                      // 发送格式：false=ASCII，true=HEX
    bool m_stopDisplay = false;                      // 停止显示开关（数据仍计数/记日志，只是不刷接收区）
    bool m_timestamp   = false;                      // 日志模式：每行开头追加毫秒级时间戳
    bool m_sendNewLine = false;                      // 发送新行：ASCII 发送末尾追加 \r\n
    bool m_autoScroll  = true;                       // 自动滚动：收到新数据时滚动到底部
    bool m_atLineStart = true;                       // 接收区当前是否处于"行首"（决定要不要加时间戳）

    int  m_hexColumn   = 0;                          // HEX 模式下当前行已显示的字节数（跨批次续行）

    QByteArray m_rxRawBuffer;                        // 接收缓存：只保留"还不完整"的那几个字节（见 .cpp 说明）
    QString m_pendingDisplay;                        // 待刷新的显示文本（批量刷新，避免高频刷 UI）
    QList<LogRecord> m_logRecords;                   // 会话日志记录（有上限）
    qint64 m_logBytes = 0;                           // 日志记录占用的总字节数（用于容量裁剪）
    qint64 m_rxBytes  = 0;                           // 已接收字节数
    qint64 m_txBytes  = 0;                           // 已发送字节数
    QStringList m_portNames;                         // 下拉框当前的端口名列表（用于判断"有没有变化"）

    /* ---------- 容量与节奏常量（集中在这里，方便统一调整） ---------- */
    static constexpr int    kMaxDisplayBlocks   = 5000;             // 接收区最多保留 5000 行，超出自动丢弃最旧的
    static constexpr int    kMaxSendLogBlocks   = 2000;             // 发送记录区最多保留 2000 行
    static constexpr int    kMaxRawBuffer       = 4 * 1024;         // 接收缓存兜底上限：正常只有 1 字节，防异常膨胀
    static constexpr int    kMaxLogRecords      = 20000;            // 日志记录最多 20000 条
    static constexpr qint64 kMaxLogBytes        = 8LL * 1024 * 1024;// 日志记录总字节上限 8 MB
    static constexpr int    kHexBytesPerLine    = 16;               // HEX 显示每行 16 字节
    static constexpr int    kFlushIntervalMs    = 50;               // 显示批量刷新周期：50ms（最多 20 次/秒）
    static constexpr int    kPortScanIntervalMs = 1000;             // 端口扫描周期：1000ms
    static constexpr int    kStatusMessageMs    = 6000;             // 状态栏提示保留时长
};

#endif // WIDGET_H                                   // 头文件保护宏结束
