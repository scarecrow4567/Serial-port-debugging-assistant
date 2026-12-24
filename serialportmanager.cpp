#include "serialportmanager.h"                       // 包含本类声明
#include <QRegularExpression>                      // 正则表达式：用于校验 HEX 输入字符合法性

SerialPortManager::SerialPortManager(QObject *parent)
    : QObject(parent)                              // 把父对象交给 QObject，纳入 Qt 对象树内存管理
{
    m_port = new QSerialPort(this);                // 创建串口对象，父对象为 this，随本类析构自动释放

    /* 关键修复：信号只在构造时连接一次。
     * 原代码每次点"打开串口"都 connect 一次，导致收一帧显示 N 遍；
     * 还连接了不存在的槽 receiveInfo()，运行时持续报警告。 */
    connect(m_port, &QSerialPort::readyRead,       // 串口驱动缓冲区有可读数据时触发该信号
            this, &SerialPortManager::onReadyRead);// 转交给本类槽函数统一读取

    connect(m_port, &QSerialPort::errorOccurred,   // 串口运行期错误信号（Qt6 中替代旧的 error() 信号）
            this, &SerialPortManager::onPortError);// 转交给本类错误处理槽
}

SerialPortManager::~SerialPortManager()
{
    if (m_port->isOpen())                          // 析构时若串口还开着
        m_port->close();                           // 主动关闭，避免端口句柄泄漏导致下次"被占用"
}

QList<QSerialPortInfo> SerialPortManager::availablePorts()
{
    /* 关键修复：直接返回系统枚举结果。
     * 原代码对每个端口 open() 试开再 close()：
     * ①被其他程序占用的端口会被漏掉；②配合 0ms 定时器反复开关端口，
     * 下拉框不停被 clear()，表现为"端口列表为空/选不中"。 */
    return QSerialPortInfo::availablePorts();      // Qt 内部走系统 API 枚举，无需打开端口
}

bool SerialPortManager::openPort(const Config &config, QString *errorText)
{
    if (m_port->isOpen())                          // 防御：若已有打开的串口
        m_port->close();                           // 先关闭，保证参数切换干净生效

    m_port->setPortName(config.portName);          // 设置端口名（如 COM3）
    m_port->setBaudRate(config.baudRate);          // 设置波特率（qint32 直传，天然支持自定义波特率）
    m_port->setDataBits(config.dataBits);          // 设置数据位
    m_port->setStopBits(config.stopBits);          // 设置停止位
    m_port->setParity(config.parity);              // 设置校验位（映射已在界面层修正：奇→Odd，偶→Even）
    m_port->setFlowControl(QSerialPort::NoFlowControl); // 无流控：TTL 串口调试最常用的配置

    if (!m_port->open(QIODevice::ReadWrite)) {     // 以读写模式打开串口，失败进入错误分支
        if (errorText) {                           // 调用方需要错误原因时
            switch (m_port->error()) {             // 按错误码翻译成用户能看懂的中文提示
            case QSerialPort::PermissionError:     // Windows 下最常见的"端口被占用"
                *errorText = QStringLiteral("端口被占用或无访问权限：请关闭其他串口工具/烧录软件后重试。");
                break;
            case QSerialPort::DeviceNotFoundError: // 端口不存在（刚被拔出）
                *errorText = QStringLiteral("找不到该串口：设备可能已拔出，请重新插拔后点击\"刷新端口\"。");
                break;
            case QSerialPort::OpenError:           // 设备已被打开
                *errorText = QStringLiteral("该串口已被其他程序打开，请先释放占用。");
                break;
            default:                               // 其他错误直接透传系统描述
                *errorText = m_port->errorString();
                break;
            }
        }
        return false;                              // 打开失败
    }

    m_port->clear();                               // 清空驱动收发缓冲里的历史残留数据，保证从干净状态开始
    return true;                                   // 打开成功
}

void SerialPortManager::closePort()
{
    if (m_port->isOpen())                          // 只有打开状态才需要关闭
        m_port->close();                           // 关闭串口并释放系统句柄
}

bool SerialPortManager::isOpen() const
{
    return m_port->isOpen();                       // 透传串口打开状态
}

qint64 SerialPortManager::sendBytes(const QByteArray &data)
{
    if (!m_port->isOpen())                         // 未打开串口时不允许发送
        return -1;                                 // 返回 -1 表示发送失败
    return m_port->write(data);                    // 写入原始字节，返回实际写入长度
}

QByteArray SerialPortManager::hexTextToBytes(const QString &text, bool *ok)
{
    QString compact = text;                        // 拷贝输入文本，准备剔除分隔符
    compact.remove(QRegularExpression(QStringLiteral("[\\s,;]"))); // 去掉空格/换行/制表符/逗号/分号
    compact.remove(QStringLiteral("0x"), Qt::CaseInsensitive);     // 兼容 "0xAA 0x01" 写法

    /* 关键修复：HEX 发送必须"解析成字节"再发。
     * 原代码把文本 toHex() 后发出的是十六进制字符本身（发 "A" 变成发 '4','1' 两个字节），语义完全错误。
     * QByteArray::fromHex() 会静默跳过非法字符，所以必须先自行校验。 */
    const bool valid = (compact.size() % 2 == 0)   // 字节必须成对：每 2 个十六进制字符 = 1 字节
            && QRegularExpression(QStringLiteral("^[0-9a-fA-F]*$")).match(compact).hasMatch(); // 只允许 0-9 a-f

    if (ok)                                        // 调用方需要校验结果时
        *ok = valid;                               // 回写格式是否合法
    if (!valid)                                    // 格式非法
        return QByteArray();                       // 返回空数组，由界面层弹窗提示
    return QByteArray::fromHex(compact.toLatin1());// 合法则真正解析为字节数组，如 "AA01" → {0xAA, 0x01}
}

QString SerialPortManager::bytesToHexText(const QByteArray &data)
{
    return QString::fromLatin1(data.toHex(' ').toUpper()); // toHex(' ')：每字节转 2 个十六进制字符并以空格分隔，再转大写
}

void SerialPortManager::onReadyRead()
{
    const QByteArray data = m_port->readAll();     // 一次性读走驱动缓冲区全部数据（异步接收，不阻塞 UI）
    if (!data.isEmpty())                           // 空包无意义
        emit dataReceived(data);                   // 通过信号把原始字节交给界面层（显示/波形各自处理）
}

void SerialPortManager::onPortError(QSerialPort::SerialPortError error)
{
    if (error == QSerialPort::NoError)             // NoError 是状态复位通知，不是错误
        return;                                    // 直接忽略
    if (!m_port->isOpen())                         // 打开失败的错误已由 openPort() 返回值处理
        return;                                    // 这里只处理"运行中"的错误，避免重复弹窗

    const QString reason = m_port->errorString();  // 先取出系统错误描述（close 后会被重置）
    m_port->close();                               // 运行中出错（典型：USB 拔出触发 ResourceError）立即关闭串口
    emit runtimeError(QStringLiteral("串口连接中断：%1").arg(reason)); // 通知界面层弹窗并复位按钮/下拉框状态
}