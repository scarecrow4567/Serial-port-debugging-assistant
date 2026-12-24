#include "serialportmanager.h"                       // 包含本类声明

#include <QRegularExpression>                        // 正则表达式：切分 HEX 输入、端口名自然排序
#include <algorithm>                                 // std::sort：给串口列表排序

namespace {                                          // 匿名命名空间：本文件内部使用的辅助函数，不对外暴露

/* 端口名自然排序：把 "COM10" 拆成 ("COM", 10)，这样 COM2 排在 COM10 前面，
 * 而不是按字符串排序得到的 COM10 在 COM2 前面。 */
bool portNameLessThan(const QString &a, const QString &b)
{
    static const QRegularExpression re(QStringLiteral("^(.*?)(\\d+)$")); // 末尾数字分组
    const QRegularExpressionMatch ma = re.match(a);  // 匹配左侧端口名
    const QRegularExpressionMatch mb = re.match(b);  // 匹配右侧端口名

    if (ma.hasMatch() && mb.hasMatch()) {            // 两边都是"前缀+数字"形式
        const int prefixCmp = ma.captured(1).compare(mb.captured(1), Qt::CaseInsensitive); // 先比前缀
        if (prefixCmp != 0)                          // 前缀不同
            return prefixCmp < 0;                    // 直接按前缀排
        return ma.captured(2).toLongLong() < mb.captured(2).toLongLong(); // 前缀相同按数字大小排
    }
    return a.compare(b, Qt::CaseInsensitive) < 0;    // 其它形式退化为普通字符串比较
}

} // namespace                                       // 匿名命名空间结束

SerialPortManager::SerialPortManager(QObject *parent)
    : QObject(parent)                                // 把父对象交给 QObject，纳入 Qt 对象树内存管理
{
    setObjectName(QStringLiteral("serialManager"));  // 起对象名：自动化测试用 findChild 找得到

    m_port = new QSerialPort(this);                  // 创建串口对象，父对象为 this，随本类析构自动释放

    /* 关键点：信号只在构造时连接一次。
     * 原代码每次点"打开串口"都 connect 一次，导致收一帧显示 N 遍；
     * 还连接了不存在的槽 receiveInfo()，运行时持续报警告。 */
    connect(m_port, &QSerialPort::readyRead,         // 串口驱动缓冲区有可读数据时触发该信号
            this, &SerialPortManager::onReadyRead);  // 转交给本类槽函数统一读取

    connect(m_port, &QSerialPort::errorOccurred,     // 串口运行期错误信号（Qt6 中替代旧的 error() 信号）
            this, &SerialPortManager::onPortError);  // 转交给本类错误处理槽
}

SerialPortManager::~SerialPortManager()
{
    if (m_port->isOpen())                            // 析构时若串口还开着
        m_port->close();                             // 主动关闭，避免端口句柄泄漏导致下次"被占用"
}

QList<QSerialPortInfo> SerialPortManager::availablePorts()
{
    /* 关键点：直接返回系统枚举结果，不试开任何端口。
     * 原代码对每个端口 open() 试开再 close()：
     * ①被其他程序占用的端口会被漏掉；②配合 0ms 定时器反复开关端口，
     * 下拉框不停被 clear()，表现为"端口列表为空/选不中"。 */
    QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts(); // Qt 内部走系统 API 枚举，无需打开端口

    std::sort(ports.begin(), ports.end(),             // 按端口名自然排序，列表顺序稳定不跳动
              [](const QSerialPortInfo &x, const QSerialPortInfo &y) {
                  return portNameLessThan(x.portName(), y.portName());
              });
    return ports;                                    // 返回排序后的列表
}

QStringList SerialPortManager::availablePortNames()
{
    QStringList names;                               // 准备存放端口名
    const QList<QSerialPortInfo> ports = availablePorts(); // 复用上面的枚举+排序
    names.reserve(ports.size());                     // 预分配，避免多次扩容
    for (const QSerialPortInfo &info : ports)        // 逐个取出
        names.append(info.portName());               // 只保留端口名
    return names;                                    // 返回端口名列表
}

bool SerialPortManager::openPort(const Config &config, QString *errorText)
{
    if (errorText)                                   // 调用方需要错误原因时
        errorText->clear();                          // 先清空，避免残留上一次的错误

    /* ---- 打开前先检查参数，避免把非法配置丢给驱动 ---- */
    const QString portName = config.portName.trimmed(); // 去掉端口名首尾空白
    if (portName.isEmpty()) {                        // 没选端口
        if (errorText)
            *errorText = QStringLiteral("未选择串口，请先在“端口”下拉框中选择一个串口。");
        return false;                                // 打开失败
    }
    if (config.baudRate <= 0) {                      // 波特率非法
        if (errorText)
            *errorText = QStringLiteral("波特率无效（%1），请输入大于 0 的整数。").arg(config.baudRate);
        return false;                                // 打开失败
    }

    if (m_port->isOpen())                            // 防御：若已有打开的串口
        m_port->close();                             // 先关闭，保证参数切换干净生效

    m_port->setPortName(portName);                   // 设置端口名（如 COM3）
    m_port->setBaudRate(config.baudRate);            // 设置波特率（qint32 直传，天然支持自定义波特率）
    m_port->setDataBits(config.dataBits);            // 设置数据位
    m_port->setStopBits(config.stopBits);            // 设置停止位
    m_port->setParity(config.parity);                // 设置校验位（映射由 parityFromText 保证：奇→Odd，偶→Even）
    m_port->setFlowControl(config.flowControl);      // 设置流控制（与界面"流控制"下拉框一致）

    if (!m_port->open(QIODevice::ReadWrite)) {       // 以读写模式打开串口，失败进入错误分支
        if (errorText) {                             // 调用方需要错误原因时
            switch (m_port->error()) {               // 按错误码翻译成用户能看懂的中文提示
            case QSerialPort::PermissionError:       // Windows 下最常见的"端口被占用"
                *errorText = QStringLiteral("端口被占用或无访问权限：请关闭其他串口工具/烧录软件后重试。");
                break;
            case QSerialPort::DeviceNotFoundError:   // 端口不存在（刚被拔出）
                *errorText = QStringLiteral("找不到该串口：设备可能已拔出，请重新插拔后点击“刷新端口”。");
                break;
            case QSerialPort::OpenError:             // 设备已被打开
                *errorText = QStringLiteral("该串口已被其他程序打开，请先释放占用。");
                break;
            default:                                 // 其他错误直接透传系统描述
                *errorText = QStringLiteral("打开失败：%1").arg(m_port->errorString());
                break;
            }
        }
        return false;                                // 打开失败
    }

    m_port->clear();                                 // 清空驱动收发缓冲里的历史残留数据，保证从干净状态开始
    return true;                                     // 打开成功
}

void SerialPortManager::closePort()
{
    if (m_port->isOpen())                            // 只有打开状态才需要关闭
        m_port->close();                             // 关闭串口并释放系统句柄
}

bool SerialPortManager::isOpen() const
{
    return m_port->isOpen();                         // 透传串口打开状态
}

QString SerialPortManager::portName() const
{
    return m_port->portName();                       // 透传串口名
}

SerialPortManager::Config SerialPortManager::appliedConfig() const
{
    Config c;                                        // 准备一个配置结构体
    c.portName    = m_port->portName();              // 回读端口名
    c.baudRate    = m_port->baudRate();              // 回读波特率
    c.dataBits    = m_port->dataBits();              // 回读数据位
    c.stopBits    = m_port->stopBits();              // 回读停止位
    c.parity      = m_port->parity();                // 回读校验位
    c.flowControl = m_port->flowControl();           // 回读流控制
    return c;                                        // 返回"实际生效"的配置
}

qint64 SerialPortManager::sendBytes(const QByteArray &data)
{
    if (!m_port->isOpen())                           // 未打开串口时不允许发送
        return -1;                                   // 返回 -1 表示发送失败
    return m_port->write(data);                      // 写入原始字节，返回实际写入长度
}

qint32 SerialPortManager::baudRateFromText(const QString &text, bool *ok)
{
    bool converted = false;                          // toInt 的转换成功标志
    const qint32 value = text.trimmed().toInt(&converted); // 去掉首尾空白后转整数
    const bool valid = converted && value > 0;       // 必须是转换成功且大于 0
    if (ok)                                          // 调用方需要结果时
        *ok = valid;                                 // 回写是否合法
    return valid ? value : 0;                        // 非法时返回 0，由界面层提示
}

QSerialPort::DataBits SerialPortManager::dataBitsFromText(const QString &text)
{
    switch (text.trimmed().toInt()) {                // 把下拉框文字转成整数再映射
    case 5:  return QSerialPort::Data5;              // 5 位数据位
    case 6:  return QSerialPort::Data6;              // 6 位数据位
    case 7:  return QSerialPort::Data7;              // 7 位数据位
    case 8:  return QSerialPort::Data8;              // 8 位数据位
    default: return QSerialPort::Data8;              // 未知值按最常用的 8 位处理
    }
}

QSerialPort::StopBits SerialPortManager::stopBitsFromText(const QString &text)
{
    const QString t = text.trimmed();                // 去掉首尾空白
    if (t == QLatin1String("2"))                     // "2"
        return QSerialPort::TwoStop;                 // → 2 个停止位
    if (t == QLatin1String("1.5"))                   // "1.5"
        return QSerialPort::OneAndHalfStop;          // → 1.5 个停止位
    return QSerialPort::OneStop;                     // 其余（含 "1"）→ 1 个停止位
}

QSerialPort::Parity SerialPortManager::parityFromText(const QString &text)
{
    /* 关键修复点：奇偶映射。
     * 原代码"奇"→EvenParity、"偶"→MarkParity，两个都接错了；
     * 这里用 contains 匹配，界面文字后面带说明也不怕（例如"奇校验"）。
     *
     * 【踩坑提醒】这里必须用 QStringLiteral，不能用 QLatin1String！
     * QLatin1String 只能表示 Latin-1（单字节）字符，源码里的中文是 UTF-8 多字节，
     * 写成 QLatin1String("奇") 会被当成 3 个奇怪的拉丁字符，永远匹配不上中文，
     * 结果"奇校验"会被悄悄当成"无校验"——自动化测试就是靠这一条抓出来的。 */
    if (text.contains(QStringLiteral("奇")))          // 界面选中"奇"
        return QSerialPort::OddParity;               // → 奇校验
    if (text.contains(QStringLiteral("偶")))          // 界面选中"偶"
        return QSerialPort::EvenParity;              // → 偶校验
    return QSerialPort::NoParity;                    // 其余（"无"）→ 无校验
}

QSerialPort::FlowControl SerialPortManager::flowControlFromText(const QString &text)
{
    if (text.contains(QStringLiteral("硬件")))        // 界面选中"硬件(RTS/CTS)"（同样不能用 QLatin1String）
        return QSerialPort::HardwareControl;         // → 硬件流控
    if (text.contains(QStringLiteral("软件")))        // 界面选中"软件(XON/XOFF)"
        return QSerialPort::SoftwareControl;         // → 软件流控
    return QSerialPort::NoFlowControl;               // 其余（"无"）→ 无流控
}

QString SerialPortManager::describeConfig(const Config &config)
{
    QString parityText;                              // 校验位缩写
    switch (config.parity) {                         // 按枚举生成缩写
    case QSerialPort::NoParity:    parityText = QStringLiteral("N"); break;   // N = 无校验
    case QSerialPort::EvenParity:  parityText = QStringLiteral("E"); break;   // E = 偶校验
    case QSerialPort::OddParity:   parityText = QStringLiteral("O"); break;   // O = 奇校验
    case QSerialPort::MarkParity:  parityText = QStringLiteral("M"); break;   // M = 标记位恒 1
    case QSerialPort::SpaceParity: parityText = QStringLiteral("S"); break;   // S = 标记位恒 0
    default:                        parityText = QStringLiteral("?"); break; // 未知
    }

    QString stopText;                                // 停止位文字
    switch (config.stopBits) {                       // 按枚举生成
    case QSerialPort::OneStop:        stopText = QStringLiteral("1");   break; // 1 位
    case QSerialPort::OneAndHalfStop: stopText = QStringLiteral("1.5"); break; // 1.5 位
    case QSerialPort::TwoStop:        stopText = QStringLiteral("2");   break; // 2 位
    default:                         stopText = QStringLiteral("?");   break; // 未知
    }

    QString flowText;                                // 流控文字
    switch (config.flowControl) {                    // 按枚举生成
    case QSerialPort::NoFlowControl:   flowText = QStringLiteral("无流控");   break;
    case QSerialPort::HardwareControl: flowText = QStringLiteral("硬件流控"); break;
    case QSerialPort::SoftwareControl: flowText = QStringLiteral("软件流控"); break;
    default:                          flowText = QStringLiteral("未知流控"); break;
    }

    return QStringLiteral("%1 %2 %3%4%5 %6")         // 拼成 "COM3 9600 8N1 无流控"
            .arg(config.portName)                    // 端口名
            .arg(config.baudRate)                    // 波特率
            .arg(static_cast<int>(config.dataBits))  // 数据位（Data5=5 … Data8=8）
            .arg(parityText)                         // 校验位缩写
            .arg(stopText)                           // 停止位
            .arg(flowText);                          // 流控
}

QByteArray SerialPortManager::hexTextToBytes(const QString &text, bool *ok, QString *error)
{
    if (ok)                                          // 默认先按失败处理
        *ok = false;
    if (error)                                       // 调用方需要错误说明时
        error->clear();                              // 先清空

    /* 关键修复：HEX 发送必须"解析成字节"再发。
     * 原代码把文本 toHex() 后发出的是十六进制字符本身（输入 "01" 会发出 '0','1' 两个字符），
     * 语义完全错误。这里按分隔符切分，逐段校验后交给 QByteArray::fromHex() 解析。
     * 注意：QByteArray::fromHex() 会静默跳过非法字符，所以必须先自行校验，不能直接调用。 */

    /* 分隔符：空白（半角空格/制表/换行）、全角空格、逗号、分号 */
    static const QRegularExpression separator(
            QStringLiteral("[\\s,;%1]+").arg(QChar(0x3000)));  // U+3000 是中文输入法下的全角空格
    const QStringList tokens = text.split(separator, Qt::SkipEmptyParts); // 切分成若干字段

    QString compact;                                 // 去掉分隔符和 0x 前缀后的纯十六进制串
    int index = 0;                                   // 字段序号（用于报错定位）
    for (const QString &token : tokens) {            // 逐个字段检查
        ++index;                                     // 序号自增
        QString body = token;                        // 拷贝一份，准备去掉 0x 前缀
        if (body.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) // 兼容 "0xAA" 写法
            body = body.mid(2);                      // 去掉前缀

        if (body.isEmpty()) {                        // 只有 "0x" 没有数字
            if (error)
                *error = QStringLiteral("第 %1 个字段“%2”只有 0x 前缀，缺少十六进制数字。")
                                 .arg(index).arg(token);
            return QByteArray();                     // 返回空数组
        }

        for (const QChar ch : body) {                // 逐字符检查是否十六进制字符
            const ushort u = ch.unicode();           // 取 Unicode 码点
            const bool isDigit = (u >= '0' && u <= '9');                      // 0-9
            const bool isHexLetter = (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F'); // a-f / A-F
            if (!isDigit && !isHexLetter) {          // 出现非法字符
                if (error)
                    *error = QStringLiteral("第 %1 个字段“%2”含有非法字符“%3”，只允许 0-9 与 A-F。")
                                     .arg(index).arg(token).arg(ch);
                return QByteArray();                 // 返回空数组
            }
        }
        compact += body;                             // 合法字段拼接到总串
    }

    if (compact.isEmpty()) {                         // 整个输入没有任何十六进制字符
        if (ok)                                      // 这不算格式错误
            *ok = true;                              // 标记合法
        return QByteArray();                         // 但没有数据可发，由调用方提示"内容为空"
    }

    if (compact.size() % 2 != 0) {                   // 奇数个十六进制字符：最后一个字节不完整
        if (error)
            *error = QStringLiteral("十六进制字符共 %1 个（奇数），每个字节必须由 2 个十六进制字符组成，请补齐或删掉最后一个字符。")
                             .arg(compact.size());
        return QByteArray();                         // 返回空数组
    }

    if (ok)                                          // 校验通过
        *ok = true;                                  // 标记合法
    return QByteArray::fromHex(compact.toLatin1());  // 真正解析为字节数组，如 "AA01" → {0xAA, 0x01}
}

QString SerialPortManager::bytesToHexText(const QByteArray &data)
{
    return QString::fromLatin1(data.toHex(' ').toUpper()); // toHex(' ')：每字节转 2 个十六进制字符并以空格分隔，再转大写
}

void SerialPortManager::onReadyRead()
{
    const QByteArray data = m_port->readAll();       // 一次性读走驱动缓冲区全部数据（异步接收，不阻塞 UI）
    if (!data.isEmpty())                             // 空包无意义
        emit dataReceived(data);                     // 通过信号把原始字节交给界面层（显示/波形各自处理）
}

void SerialPortManager::onPortError(QSerialPort::SerialPortError error)
{
    if (error == QSerialPort::NoError)               // NoError 是状态复位通知，不是错误
        return;                                      // 直接忽略
    if (!m_port->isOpen())                           // 打开失败的错误已由 openPort() 返回值处理
        return;                                      // 这里只处理"运行中"的错误，避免重复弹窗

    const QString reason = m_port->errorString();    // 先取出系统错误描述（close 后会被重置）

    switch (error) {                                 // 区分致命与非致命
    case QSerialPort::ResourceError:                 // 典型：USB 设备被拔出
    case QSerialPort::DeviceNotFoundError:           // 设备消失
    case QSerialPort::PermissionError:               // 权限被回收（其它程序抢占）
    case QSerialPort::OpenError:                     // 句柄失效
        m_port->close();                             // 致命错误：立即关闭串口，释放句柄
        emit runtimeError(QStringLiteral("串口连接中断：%1").arg(reason)); // 通知界面层弹窗并复位按钮/下拉框状态
        break;

    default:                                         // 读/写/超时/帧错误等：串口仍可用
        emit portWarning(QStringLiteral("串口警告：%1").arg(reason)); // 只在状态栏提示，不打断用户操作
        break;
    }
}
