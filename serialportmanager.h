#ifndef SERIALPORTMANAGER_H                          // 头文件保护宏：防止重复包含
#define SERIALPORTMANAGER_H                          // 定义保护宏

#include <QObject>                                   // QObject：Qt 对象模型基类，提供信号槽与父子内存管理
#include <QSerialPort>                               // QSerialPort：串口读写核心类（打开/关闭/参数配置/收发）
#include <QSerialPortInfo>                           // QSerialPortInfo：串口枚举类（列出系统当前所有可用 COM 口）
#include <QStringList>                               // QStringList：字符串列表容器
#include <QByteArray>                                // QByteArray：字节数组，串口收发的原始数据载体

/*
 * SerialPortManager —— 串口设备层封装类
 * 职责：只负责"串口本身"的枚举、开关、参数配置、字节收发与错误上报，
 *       不包含任何界面代码；界面层(Widget)通过信号槽与它交互。
 * 好处：UI 与硬件解耦，后续接 STM32 / Modbus RTU 时只需扩展本类。
 *
 * 本类里的 static 函数都是"纯函数"（不依赖串口是否打开），
 * 因此可以在没有硬件的情况下被自动化测试直接验证。
 */
class SerialPortManager : public QObject             // 继承 QObject 才能使用信号槽机制
{
    Q_OBJECT                                         // Qt 元对象宏：启用信号槽/运行时类型信息，moc 会处理它

public:
    /* 串口参数配置结构体：把 6 个参数打包传递，避免函数参数过长 */
    struct Config {
        QString portName;                            // 端口名，如 "COM3"
        qint32 baudRate = 9600;                      // 波特率，默认 9600（支持任意自定义值）
        QSerialPort::DataBits dataBits = QSerialPort::Data8;      // 数据位，默认 8 位
        QSerialPort::StopBits stopBits = QSerialPort::OneStop;    // 停止位，默认 1 位
        QSerialPort::Parity   parity   = QSerialPort::NoParity;   // 校验位，默认无校验
        QSerialPort::FlowControl flowControl = QSerialPort::NoFlowControl; // 流控制，默认无流控
    };

    explicit SerialPortManager(QObject *parent = nullptr);   // 构造函数：创建内部 QSerialPort 并建立一次性信号连接
    ~SerialPortManager() override;                   // 析构函数：确保退出前关闭串口，释放系统资源

    /* ---------- 串口枚举（不打开端口） ---------- */
    static QList<QSerialPortInfo> availablePorts();  // 静态方法：枚举系统可用串口，按端口名自然排序（COM2 排在 COM10 前）
    static QStringList availablePortNames();         // 便捷方法：只取端口名列表

    /* ---------- 串口生命周期 ---------- */
    bool openPort(const Config &config, QString *errorText = nullptr); // 按配置打开串口；失败时把友好错误原因写入 errorText
    void closePort();                                // 关闭串口（未打开时调用也安全）
    bool isOpen() const;                             // 查询串口当前是否处于打开状态
    QString portName() const;                        // 当前串口名（未打开时为空或上次设置的值）
    Config appliedConfig() const;                    // 回读串口"实际生效"的参数，用于核对界面与实际是否一致
    qint64 sendBytes(const QByteArray &data);        // 发送原始字节，返回实际写入字节数（-1 表示失败）

    /* ---------- 界面文字 → Qt 枚举 的映射（纯函数，可单元测试） ---------- */
    static qint32 baudRateFromText(const QString &text, bool *ok = nullptr);          // "115200" → 115200；非法返回 0 且 ok=false
    static QSerialPort::DataBits dataBitsFromText(const QString &text);               // "5/6/7/8" → Data5~Data8
    static QSerialPort::StopBits stopBitsFromText(const QString &text);               // "1/2/1.5" → 对应停止位
    static QSerialPort::Parity   parityFromText(const QString &text);                 // "无/奇/偶" → NoParity/OddParity/EvenParity
    static QSerialPort::FlowControl flowControlFromText(const QString &text);         // "无/硬件/软件" → 对应流控
    static QString describeConfig(const Config &config);                              // 生成 "COM3 9600 8N1 无流控" 这样的可读描述

    /* ---------- HEX 工具：发送时"文本→字节"，接收时"字节→文本"，两个方向语义必须分清 ---------- */
    static QByteArray hexTextToBytes(const QString &text, bool *ok = nullptr, QString *error = nullptr); // "AA BB 01" → 3 字节；非法时 ok=false 且 error 给出原因
    static QString bytesToHexText(const QByteArray &data);                     // 字节数组 → "AA BB 01" 形式的显示字符串

signals:
    void dataReceived(const QByteArray &data);       // 信号：串口收到一批数据时发出，由界面层接收显示
    void runtimeError(const QString &message);       // 信号：致命错误（设备被拔出等），此时串口已被本类关闭
    void portWarning(const QString &message);        // 信号：非致命错误（读写/帧错误等），串口仍保持打开

private slots:
    void onReadyRead();                              // 槽：响应 QSerialPort::readyRead，读走全部缓冲数据
    void onPortError(QSerialPort::SerialPortError error); // 槽：响应运行期错误（ResourceError=设备被拔出等）

private:
    QSerialPort *m_port = nullptr;                   // 真正干活的串口对象，以 this 为父对象，自动内存管理
};

#endif // SERIALPORTMANAGER_H                        // 头文件保护宏结束
