#include "widget.h"                                  // 本类声明
#include "ui_widget.h"                               // uic 根据 widget.ui 生成的界面代码
#include "waveformwidget.h"                          // 实时波形控件（Qt Charts）

#include <QTimer>                                    // 定时器：循环发送 / 端口扫描 / 显示刷新 / 状态提示
#include <QDateTime>                                 // 毫秒级时间戳
#include <QMessageBox>                               // 友好错误/提示弹窗
#include <QFileDialog>                               // 保存路径选择对话框
#include <QFile>                                     // 文件读写
#include <QFileInfo>                                 // 文件信息（判断文件是否存在）
#include <QDir>                                      // 目录创建
#include <QTextStream>                               // 文本流写入（UTF-8）
#include <QIntValidator>                             // 发送周期输入框整数校验
#include <QTextCursor>                               // 控制接收区光标
#include <QScrollBar>                                // 接收区滚动条（自动滚动开关用）
#include <QCloseEvent>                               // 窗口关闭事件
#include <QComboBox>                                 // 下拉框
#include <QLineEdit>                                 // 输入框
#include <QTextEdit>                                 // 多行文本框
#include <QCheckBox>                                 // 复选框
#include <QRadioButton>                              // 单选框
#include <QPushButton>                               // 按钮
#include <QLabel>                                    // 标签
#include <QTabWidget>                                // 标签页容器
#include <QListWidget>                               // 快捷指令列表
#include <QListWidgetItem>                           // 快捷指令列表项
#include <QStandardPaths>                            // 系统标准目录（存放快捷指令文件）
#include <QJsonDocument>                             // JSON 文档
#include <QJsonObject>                               // JSON 对象
#include <QJsonArray>                                // JSON 数组

/* =====================================================================
 * 接收缓存设计说明（对应需求"接收缓存 / 不丢数据 / 不卡 UI"）
 *
 * 1) 原始字节缓存 m_rxRawBuffer
 *    只保存"还不能正确显示"的那几个字节：ASCII 显示时，末尾如果是一个
 *    还没等到后续字节的 GBK 首字节（0x81~0xFE），就先留着，等下一批数据
 *    拼齐再解码，避免中文被拆成乱码。正常情况下它只有 0~1 字节，
 *    不会随接收量增长；kMaxRawBuffer 只是异常兜底。
 *
 * 2) 显示缓存 m_pendingDisplay + 50ms 定时器
 *    收到的文本先攒在字符串里，每 50ms 统一插入接收区一次（最多 20 次/秒）。
 *    高速接收时 UI 不需要每来一个包就重排一次，界面不会卡。
 *
 * 3) 接收区行数上限 kMaxDisplayBlocks
 *    QTextDocument::setMaximumBlockCount(5000)：超过 5000 行时 Qt 自动丢弃
 *    最旧的行，显示缓存不会无限增长。
 *
 * 4) 会话日志 m_logRecords
 *    每批收发都记一条"时间 + 方向 + 原始字节"，条数与总字节都有上限
 *    （20000 条 / 8MB）。导出 txt/CSV 时用它重新渲染，所以即使接收区被清空、
 *    或者显示行数被裁剪，日志导出仍然完整。
 *
 * 数据流：串口 → readAll() → dataReceived 信号 → 计数/日志/波形
 *                                        → 接收缓存 → 显示缓存 → 接收区
 * ===================================================================== */

Widget::Widget(QWidget *parent)
    : QWidget(parent)                                // 基类初始化
    , ui(new Ui::Widget)                             // 创建界面对象
{
    ui->setupUi(this);                               // 加载 widget.ui（内部完成 connectSlotsByName 自动连接）
    setWindowTitle(QStringLiteral("橙火串口调试助手")); // 项目标识：自定义窗口标题

    /* ---------- 界面控件的初始状态 ---------- */
    ui->textEdit->setReadOnly(true);                 // 接收区只读，防止误编辑
    ui->textEdit_2->setReadOnly(true);               // 发送记录区只读
    ui->textEdit->document()->setMaximumBlockCount(kMaxDisplayBlocks);    // 接收区最多 5000 行
    ui->textEdit_2->document()->setMaximumBlockCount(kMaxSendLogBlocks);  // 发送记录区最多 2000 行
    ui->lineEdit_2->setValidator(new QIntValidator(1, 3600000, this));    // 周期只允许 1ms~1h 的正整数

    /* 成员初值以界面为准，避免"界面显示 ASCII 但内部状态是 HEX" */
    m_recvHex     = ui->radioButton_2->isChecked();  // 接收 HEX 选中？
    m_sendHex     = ui->radioButton_4->isChecked();  // 发送 HEX 选中？
    m_stopDisplay = ui->checkBox->isChecked();       // 停止显示
    m_timestamp   = ui->checkBox_2->isChecked();     // 日志模式
    m_sendNewLine = ui->checkBox_3->isChecked();     // 发送新行
    m_autoScroll  = ui->checkBox_5->isChecked();     // 自动滚动

    /* ---------- 设备层：串口操作全部封装在 SerialPortManager ---------- */
    m_serial = new SerialPortManager(this);          // 创建设备层对象，this 为父对象
    connect(m_serial, &SerialPortManager::dataReceived,  // 设备层收到数据
            this, &Widget::onDataReceived);          // → 计数 / 日志 / 波形 / 显示
    connect(m_serial, &SerialPortManager::runtimeError,  // 设备层致命错误（如 USB 拔出）
            this, &Widget::onPortRuntimeError);      // → 弹窗并复位
    connect(m_serial, &SerialPortManager::portWarning,   // 设备层非致命错误
            this, &Widget::onPortWarning);           // → 状态栏提示

    /* ---------- 循环发送定时器：勾选时 start(周期)，取消时 stop ---------- */
    m_autoSendTimer = new QTimer(this);              // 创建定时器
    m_autoSendTimer->setObjectName(QStringLiteral("autoSendTimer")); // 起名，便于测试定位
    connect(m_autoSendTimer, &QTimer::timeout,       // 定时时间到
            this, &Widget::on_pushButton_2_clicked); // 复用发送按钮逻辑，保证手动/自动行为一致

    /* ---------- 端口扫描定时器：每秒枚举一次，列表有变化才重建 ---------- */
    m_portScanTimer = new QTimer(this);              // 创建定时器
    m_portScanTimer->setObjectName(QStringLiteral("portScanTimer"));
    m_portScanTimer->setInterval(kPortScanIntervalMs);   // 1000ms，避免原代码 0ms 疯狂触发
    connect(m_portScanTimer, &QTimer::timeout,       // 定时时间到
            this, &Widget::refreshPorts);            // → 重新枚举串口
    m_portScanTimer->start();                        // 启动

    /* ---------- 显示批量刷新定时器：50ms 把缓存文本刷进接收区 ---------- */
    m_flushTimer = new QTimer(this);                 // 创建定时器
    m_flushTimer->setObjectName(QStringLiteral("flushTimer"));
    m_flushTimer->setInterval(kFlushIntervalMs);     // 50ms
    connect(m_flushTimer, &QTimer::timeout,          // 定时时间到
            this, &Widget::flushDisplay);            // → 刷新接收区与计数
    m_flushTimer->start();                           // 启动

    /* ---------- 状态栏提示自动清除定时器（单次触发） ---------- */
    m_statusTimer = new QTimer(this);                // 创建定时器
    m_statusTimer->setObjectName(QStringLiteral("statusTimer"));
    m_statusTimer->setSingleShot(true);              // 只触发一次
    m_statusTimer->setInterval(kStatusMessageMs);    // 6 秒后清除提示
    connect(m_statusTimer, &QTimer::timeout, this, [this]() { // Lambda 槽：到点清空提示文字
        ui->label_msg->clear();                      // 清空状态栏提示
    });

    /* ---------- 实时波形页（Qt Charts 亮点功能） ---------- */
    m_waveform = new WaveformWidget(this);           // 创建波形控件
    ui->tabWidget->addTab(m_waveform, QStringLiteral("实时波形")); // 作为新 Tab 页加入

    /* ---------- 启动时的初始化 ---------- */
    refreshQuickListUi();                            // 载入上次保存的快捷指令
    refreshPorts();                                  // 启动即枚举一次 COM 口，插上 CH340 打开软件就能看到
    setPortUiState(false);                           // 初始化为"未打开"状态的控件布局
    updateCountersUi();                              // 计数标签显示 0
    updateStatusLabel();                             // 状态标签显示"未连接"
}

Widget::~Widget()
{
    delete ui;                                       // 释放界面对象（串口/定时器/波形均有父对象，自动释放）
}

void Widget::closeEvent(QCloseEvent *event)
{
    flushDisplay();                                  // 先把还没刷出来的显示文本刷完，避免丢最后一段
    if (m_autoSendTimer)  m_autoSendTimer->stop();   // 停掉循环发送
    if (m_portScanTimer)  m_portScanTimer->stop();   // 停掉端口扫描
    if (m_flushTimer)     m_flushTimer->stop();      // 停掉显示刷新
    if (m_statusTimer)    m_statusTimer->stop();     // 停掉状态提示计时
    m_serial->closePort();                           // 关窗前关闭串口，防止句柄残留导致下次打开"被占用"
    QWidget::closeEvent(event);                      // 交还基类完成正常关闭流程
}

/* =====================================================================
 * 串口列表
 * ===================================================================== */

void Widget::refreshPorts()
{
    if (m_serial && m_serial->isOpen())              // 串口已打开时不刷新
        return;                                      // 避免重建下拉框干扰正在使用的端口

    const QList<QSerialPortInfo> infos = SerialPortManager::availablePorts(); // 枚举（不打开端口）

    QStringList names;                               // 准备端口名列表
    names.reserve(infos.size());                     // 预分配
    for (const QSerialPortInfo &info : infos)        // 逐个取出端口名
        names.append(info.portName());

    if (!updatePortCombo(names))                     // 列表没有变化
        return;                                      // 什么都不做，保留用户当前选择

    /* 列表重建后补上悬停提示（芯片型号，如 "USB-SERIAL CH340"） */
    for (const QSerialPortInfo &info : infos) {      // 遍历枚举结果
        const int index = ui->comboBox->findText(info.portName()); // 找到对应下标
        if (index >= 0)                              // 找到了
            ui->comboBox->setItemData(index, info.description(), Qt::ToolTipRole); // 设置悬停提示
    }
}

bool Widget::updatePortCombo(const QStringList &portNames)
{
    QStringList unique;                              // 去重后的列表
    for (const QString &name : portNames) {          // 逐个检查
        const QString trimmed = name.trimmed();      // 去掉首尾空白
        if (!trimmed.isEmpty() && !unique.contains(trimmed)) // 非空且未出现过
            unique.append(trimmed);                  // 加入去重列表
    }

    if (unique == m_portNames)                       // 与当前列表完全相同
        return false;                                // 不重建，保留用户的选择（避免下拉框跳动）

    const QString previous = ui->comboBox->currentText(); // 记住刷新前选中的端口

    ui->comboBox->clear();                           // 清空旧列表
    for (const QString &name : unique)               // 逐个添加
        ui->comboBox->addItem(name);                 // 下拉框显示 COM 号，如 "COM3"
    m_portNames = unique;                            // 记录当前列表

    const int index = ui->comboBox->findText(previous); // 原选择是否还在
    if (index >= 0)                                  // 还在
        ui->comboBox->setCurrentIndex(index);        // 恢复原选择
    else if (!previous.isEmpty())                    // 原选择消失了（设备被拔出）
        showStatusMessage(QStringLiteral("端口 %1 已从列表中消失。").arg(previous));

    return true;                                     // 发生了重建
}

/* =====================================================================
 * 串口打开 / 关闭
 * ===================================================================== */

void Widget::setPortUiState(bool opened)
{
    ui->comboBox->setEnabled(!opened);               // 打开后锁定端口选择，防止运行中切端口
    ui->comboBox_2->setEnabled(!opened);             // 锁定波特率
    ui->comboBox_3->setEnabled(!opened);             // 锁定数据位
    ui->comboBox_4->setEnabled(!opened);             // 锁定停止位
    ui->comboBox_5->setEnabled(!opened);             // 锁定校验位
    ui->comboBox_flow->setEnabled(!opened);          // 锁定流控制
    ui->pushButton_refresh->setEnabled(!opened);     // 打开后禁用刷新按钮
    ui->pushButton->setText(opened ? QStringLiteral("关闭串口")   // 按钮文案随状态切换
                                   : QStringLiteral("打开串口"));

    if (!opened) {                                   // 变为"未打开"状态
        if (ui->checkBox_4->isChecked())             // 若循环发送还在跑
            ui->checkBox_4->setChecked(false);       // 取消勾选（触发 toggled 槽自动停表）
        flushDisplay();                              // 把残留的显示缓存刷完
    }

    updateStatusLabel();                             // 刷新连接状态标签
}

SerialPortManager::Config Widget::currentConfig() const
{
    SerialPortManager::Config cfg;                   // 构造配置结构体（成员自带默认值）

    cfg.portName = ui->comboBox->currentText().trimmed(); // 端口名取自下拉框当前项

    bool baudOk = false;                             // 波特率是否合法
    cfg.baudRate = SerialPortManager::baudRateFromText(ui->comboBox_2->currentText(), &baudOk);
    if (!baudOk)                                     // 非法波特率
        cfg.baudRate = 0;                            // 记为 0，打开前会被拦下并提示

    cfg.dataBits    = SerialPortManager::dataBitsFromText(ui->comboBox_3->currentText());    // 数据位映射
    cfg.stopBits    = SerialPortManager::stopBitsFromText(ui->comboBox_4->currentText());    // 停止位映射
    cfg.parity      = SerialPortManager::parityFromText(ui->comboBox_5->currentText());      // 校验位映射（奇→Odd，偶→Even）
    cfg.flowControl = SerialPortManager::flowControlFromText(ui->comboBox_flow->currentText()); // 流控映射

    return cfg;                                      // 返回组装好的配置
}

void Widget::on_pushButton_refresh_clicked()
{
    refreshPorts();                                  // "刷新端口"按钮：重新枚举一次 COM 口
}

void Widget::on_pushButton_clicked()
{
    if (m_serial->isOpen()) {                        // 当前已打开 → 本次点击是"关闭串口"
        m_serial->closePort();                       // 关闭串口
        setPortUiState(false);                       // 恢复未打开状态的控件（同时停掉自动发送）
        showStatusMessage(QStringLiteral("串口已关闭。"));
        return;                                      // 结束
    }

    const SerialPortManager::Config cfg = currentConfig(); // 读取界面上的配置

    if (cfg.portName.isEmpty()) {                    // 下拉框为空 = 系统没有可用串口
        QMessageBox::warning(this, QStringLiteral("提示"),
                             QStringLiteral("未检测到可用串口。\n请检查 USB 线与 CH340 驱动，插入后点击“刷新端口”。"));
        refreshPorts();                              // 顺手再扫一次
        return;                                      // 不继续打开流程
    }

    if (cfg.baudRate <= 0) {                         // 波特率非法（例如手动输入了字母）
        QMessageBox::warning(this, QStringLiteral("参数错误"),
                             QStringLiteral("波特率无效：请输入大于 0 的整数，例如 9600、115200。"));
        return;                                      // 不打开
    }

    QString errorText;                               // 接收失败原因
    if (!m_serial->openPort(cfg, &errorText)) {      // 按界面配置打开串口
        QMessageBox::warning(this, QStringLiteral("打开串口失败"), errorText); // 友好弹窗：占用/拔出/权限
        refreshPorts();                              // 失败后刷新列表（端口可能已消失）
        return;                                      // 保持未打开状态
    }

    /* 回读"实际生效"的参数，与界面请求值核对，保证"所见即所得" */
    const SerialPortManager::Config applied = m_serial->appliedConfig();
    setPortUiState(true);                            // 打开成功：锁定配置区，按钮变"关闭串口"

    const bool same = applied.baudRate == cfg.baudRate
                   && applied.dataBits == cfg.dataBits
                   && applied.stopBits == cfg.stopBits
                   && applied.parity   == cfg.parity
                   && applied.flowControl == cfg.flowControl;
    if (same)                                        // 全部一致
        showStatusMessage(QStringLiteral("串口已打开：%1")
                          .arg(SerialPortManager::describeConfig(applied)));
    else                                             // 有参数被驱动改掉了
        showStatusMessage(QStringLiteral("注意：部分参数与界面不一致，实际生效：%1")
                          .arg(SerialPortManager::describeConfig(applied)));
}

void Widget::onPortRuntimeError(const QString &message)
{
    stopAutoSendIfNeeded();                          // 先停掉循环发送，避免弹窗被反复触发
    setPortUiState(false);                           // 串口已被设备层关闭 → 界面复位为未打开状态
    QMessageBox::warning(this, QStringLiteral("串口异常"),
                         message + QStringLiteral("\n\n串口已自动关闭，重新插拔设备后点击“刷新端口”即可恢复。"));
}

void Widget::onPortWarning(const QString &message)
{
    showStatusMessage(message);                      // 非致命错误：只在状态栏提示，不打断用户
}

/* =====================================================================
 * 发送
 * ===================================================================== */

void Widget::stopAutoSendIfNeeded()
{
    if (ui->checkBox_4->isChecked())                 // 若循环发送开启中
        ui->checkBox_4->setChecked(false);           // 先停掉，避免错误弹窗被定时器反复触发
}

bool Widget::buildSendPayload(const QString &text, QByteArray *payload,
                              QString *echo, QString *error) const
{
    payload->clear();                                // 先清空输出
    if (echo)  echo->clear();                        // 清空回显文本
    if (error) error->clear();                       // 清空错误说明

    if (text.isEmpty())                              // 空输入：合法，但没有数据可发
        return true;                                 // 由调用方提示"内容为空"

    if (m_sendHex) {                                 // ---- HEX 发送 ----
        bool ok = false;                             // 格式校验结果
        QString hexError;                            // 校验失败原因
        *payload = SerialPortManager::hexTextToBytes(text, &ok, &hexError); // "AA BB 01" → 3 字节（解析而非转字符串）
        if (!ok) {                                   // 含非法字符或长度为奇数
            if (error)
                *error = hexError;                   // 把具体原因交给调用方
            return false;                            // 不发送
        }
        if (echo)
            *echo = SerialPortManager::bytesToHexText(*payload); // 回显规范化后的十六进制串
    } else {                                         // ---- ASCII 发送 ----
        QString toSend = text;                       // 拷贝待发送文本
        if (m_sendNewLine)                           // 勾选"发送新行"
            toSend += QStringLiteral("\r\n");        // 末尾追加回车换行
        *payload = toSend.toLocal8Bit();             // 中文 Windows 下按 GBK 编码，与接收端 fromLocal8Bit 对称
        if (echo)
            *echo = text;                            // 回显原始输入
    }

    return true;                                     // 组包成功
}

void Widget::on_pushButton_2_clicked()
{
    QString text = ui->lineEdit->text();             // 默认发送输入框内容

    if (ui->comboBox_6->currentIndex() == 1) {       // 发送选项 = "快捷指令"
        QListWidgetItem *item = ui->quickList->currentItem(); // 取快捷列表当前选中项
        if (!item) {                                 // 没选中
            showStatusMessage(QStringLiteral("请先在“快捷指令”页选中一条指令。"));
            return;                                  // 不发送
        }
        text = item->text();                         // 改发选中指令
    }

    sendText(text);                                  // 走统一发送流程
}

void Widget::sendText(const QString &text)
{
    if (!m_serial->isOpen()) {                       // 未打开串口就点发送
        stopAutoSendIfNeeded();                      // 停掉循环发送
        QMessageBox::warning(this, QStringLiteral("提示"),
                             QStringLiteral("请先打开串口再发送数据。"));
        return;                                      // 结束
    }

    QByteArray payload;                              // 真正写到串口的字节
    QString echo;                                    // 发送记录区的回显文本
    QString error;                                   // 校验失败原因
    if (!buildSendPayload(text, &payload, &echo, &error)) { // 输入不合法
        stopAutoSendIfNeeded();                      // 停循环发送，防止弹窗轰炸
        QMessageBox::warning(this, QStringLiteral("发送内容有误"), error); // 明确告诉用户哪里错
        return;                                      // 绝不静默发送错误数据
    }

    if (payload.isEmpty()) {                         // 解析后没有有效字节
        stopAutoSendIfNeeded();                      // 停循环发送
        showStatusMessage(QStringLiteral("发送内容为空，未发送。"));
        return;                                      // 不发送
    }

    const qint64 written = m_serial->sendBytes(payload); // 写入串口，返回实际写入长度
    if (written < 0) {                               // 写入失败
        stopAutoSendIfNeeded();                      // 停循环发送
        QMessageBox::warning(this, QStringLiteral("发送失败"),
                             QStringLiteral("串口写入失败，请检查连接状态。"));
        return;                                      // 结束
    }

    m_txBytes += written;                            // 累加发送字节数
    appendRecord(true, payload.left(static_cast<int>(written))); // 记录"实际发出"的字节
    ui->textEdit_2->append(echo);                    // 发送成功后在发送记录区回显一行
    updateCountersUi();                              // 刷新计数标签
}

/* =====================================================================
 * 接收
 * ===================================================================== */

void Widget::onDataReceived(const QByteArray &data)
{
    if (data.isEmpty())                              // 空包直接忽略
        return;

    m_rxBytes += data.size();                        // 计数：即使"停止显示"也要统计
    m_waveform->feedData(data);                      // 原始数据喂给波形页解析数字
    appendRecord(false, data);                       // 写进会话日志（供导出）

    if (m_stopDisplay)                               // 勾选"停止显示"：只暂停接收区刷新
        return;                                      // 数据不丢：计数、日志、波形照常

    m_rxRawBuffer.append(data);                      // 新字节追加到接收缓存
    processReceiveBuffer(false);                     // 转成显示文本放进显示缓存
}

int Widget::incompleteGbkTail(const QByteArray &buffer)
{
    /* 判断缓存末尾是否剩着"半个汉字"（GBK 首字节还没等到它的后续字节）。
     *
     * 【为什么不能只看最后一个字节】
     * 早先的实现只判断"最后一个字节是否落在 0x81~0xFE"，这是错的：
     * 0x81~0xFE 既是 GBK 首字节的范围，也是后续字节的范围。
     * 例如"中文"的 GBK 编码是 D6 D0 CE C4，最后一个字节 C4 是"文"的后续字节，
     * 缓存其实已经完整，却会被误判成"半个汉字"而留下一半，显示成"中�"。
     *
     * 【正确做法】从缓存开头按 GBK 规则走一遍，看最后是否剩下一个落单的首字节。
     * 缓存起点一定是完整字符的边界（每次只保留末尾不完整的部分），所以可以放心从头扫。 */
    const int size = buffer.size();                  // 缓存长度
    int i = 0;                                       // 当前扫描位置

    while (i < size) {                               // 从头扫到尾
        const uchar lead = static_cast<uchar>(buffer.at(i)); // 当前字节

        if (lead < 0x80) {                           // 0x00~0x7F：ASCII，单个字节
            i += 1;                                  // 前进 1 字节
            continue;                                // 继续扫描
        }

        if (lead >= 0x81 && lead <= 0xFE) {          // GBK 首字节，后面必须再跟一个后续字节
            if (i + 1 >= size)                       // 后面已经没有字节了
                return 1;                            // 这就是"半个汉字"，保留这 1 个字节

            const uchar trail = static_cast<uchar>(buffer.at(i + 1));        // 它的下一个字节
            const bool trailOk = (trail >= 0x40 && trail <= 0xFE && trail != 0x7F); // 是否合法后续字节
            i += trailOk ? 2 : 1;                    // 合法：成对跳过；非法：当前字节按单字节处理
            continue;                                // 继续扫描
        }

        i += 1;                                      // 0x80 / 0xFF：非法字节，按单字节处理
    }

    return 0;                                        // 末尾完整，整段都可以解码
}

QString Widget::formatHexChunk(const QByteArray &data)
{
    static const char hexDigits[] = "0123456789ABCDEF"; // 十六进制字符表

    QString out;                                     // 输出字符串
    out.reserve(data.size() * 3 + 8);                // 预分配，减少扩容

    for (char c : data) {                            // 逐字节转换
        const uchar value = static_cast<uchar>(c);   // 无符号值 0~255
        out += QLatin1Char(hexDigits[value >> 4]);    // 高 4 位
        out += QLatin1Char(hexDigits[value & 0x0F]);  // 低 4 位
        out += QLatin1Char(' ');                     // 字节之间用空格分隔
        if (++m_hexColumn >= kHexBytesPerLine) {     // 当前行已满 16 字节
            out += QLatin1Char('\n');                // 换行
            m_hexColumn = 0;                         // 行内计数归零
        }
    }
    return out;                                      // 返回转换结果
}

void Widget::processReceiveBuffer(bool force)
{
    if (m_rxRawBuffer.isEmpty())                     // 缓存为空
        return;                                      // 无事可做

    if (m_rxRawBuffer.size() > kMaxRawBuffer)        // 兜底：缓存异常膨胀
        force = true;                                // 强制整段处理，防止无限增长

    QString text;                                    // 本批要显示的文本

    if (m_recvHex) {                                 // ---- HEX 显示 ----
        text = formatHexChunk(m_rxRawBuffer);        // 字节 → "AA BB ..."，每 16 字节换行
        m_rxRawBuffer.clear();                       // HEX 模式不需要留半包
    } else {                                         // ---- ASCII 显示 ----
        const int keep = force ? 0 : incompleteGbkTail(m_rxRawBuffer); // 末尾不完整的字节数
        const QByteArray ready = m_rxRawBuffer.left(m_rxRawBuffer.size() - keep); // 可以安全解码的部分
        m_rxRawBuffer = m_rxRawBuffer.right(keep);   // 留下不完整的部分等下一批
        if (ready.isEmpty())                         // 只有一个不完整的字节
            return;                                  // 等下一批数据

        text = QString::fromLocal8Bit(ready);        // 字节 → 本地编码文本（中文 GBK 正常显示）
        text.replace(QLatin1String("\r\n"), QLatin1String("\n")); // 统一换行，避免出现多余空行
        text.replace(QLatin1Char('\r'), QLatin1Char('\n'));       // 单独的 \r 也当换行
    }

    appendDisplayText(text);                         // 放进显示缓存，等定时器统一刷
}

void Widget::appendDisplayText(const QString &text)
{
    if (text.isEmpty())                              // 空文本
        return;                                      // 不处理

    m_pendingDisplay += text;                        // 追加到显示缓存

    if (m_pendingDisplay.size() > 64 * 1024)         // 缓存积累过大（例如一次性收到大包）
        flushDisplay();                              // 立即刷一次，避免单次插入超大文本
}

void Widget::flushDisplay()
{
    updateCountersUi();                              // 计数标签最多每秒刷 20 次，不拖慢界面

    if (m_pendingDisplay.isEmpty())                  // 没有待显示内容
        return;                                      // 结束

    const QString text = m_pendingDisplay;           // 取走缓存
    m_pendingDisplay.clear();                        // 清空缓存

    QString out;                                     // 真正要插入接收区的文本

    if (m_timestamp) {                               // ---- 日志模式：每行开头加毫秒时间戳 ----
        int pos = 0;                                 // 当前处理位置
        while (pos < text.size()) {                  // 逐行处理
            int next = text.indexOf(QLatin1Char('\n'), pos); // 找下一个换行
            if (next < 0)                            // 没找到
                next = text.size();                  // 取到末尾
            else                                     // 找到了
                next += 1;                           // 把换行符本身也算进来

            const QString chunk = text.mid(pos, next - pos); // 取出这一段
            if (m_atLineStart)                       // 处于行首
                out += QStringLiteral("[%1] ").arg(
                           QDateTime::currentDateTime().toString(QStringLiteral("hh:mm:ss.zzz")));
            out += chunk;                            // 拼上数据本身
            m_atLineStart = chunk.endsWith(QLatin1Char('\n')); // 这一段以换行结尾 → 下次是行首
            pos = next;                              // 推进位置
        }
    } else {                                         // ---- 普通模式 ----
        out = text;                                  // 原样输出
        m_atLineStart = text.endsWith(QLatin1Char('\n')); // 仍然维护行首状态，方便随时打开时间戳
    }

    QScrollBar *bar = ui->textEdit->verticalScrollBar(); // 接收区滚动条
    const int oldValue = bar->value();               // 记录当前滚动位置

    ui->textEdit->moveCursor(QTextCursor::End);      // 光标移到末尾（保证追加而不是插入到中间）
    ui->textEdit->insertPlainText(out);              // 插入文本

    if (m_autoScroll)                                // 自动滚动开启
        ui->textEdit->moveCursor(QTextCursor::End);  // 滚动到底部
    else                                             // 自动滚动关闭
        bar->setValue(oldValue);                     // 还原原来的滚动位置，方便用户往上翻看
}

/* =====================================================================
 * 计数与状态栏
 * ===================================================================== */

qint64 Widget::receivedBytes() const
{
    return m_rxBytes;                                // 返回已接收字节数
}

qint64 Widget::sentBytes() const
{
    return m_txBytes;                                // 返回已发送字节数
}

int Widget::logRecordCount() const
{
    return m_logRecords.size();                      // 返回日志记录条数
}

void Widget::updateCountersUi()
{
    ui->label_rx->setText(QStringLiteral("接收：%1 字节").arg(m_rxBytes)); // 接收计数
    ui->label_tx->setText(QStringLiteral("发送：%1 字节").arg(m_txBytes)); // 发送计数
}

void Widget::updateStatusLabel()
{
    if (m_serial && m_serial->isOpen()) {            // 已连接
        ui->label_status->setText(QStringLiteral("● 已连接  %1")
                                  .arg(SerialPortManager::describeConfig(m_serial->appliedConfig())));
        ui->label_status->setStyleSheet(QStringLiteral("color: rgb(80, 220, 120);")); // 绿色
    } else {                                         // 未连接
        ui->label_status->setText(QStringLiteral("● 未连接"));
        ui->label_status->setStyleSheet(QStringLiteral("color: rgb(230, 90, 90);")); // 红色
    }
}

void Widget::showStatusMessage(const QString &message)
{
    ui->label_msg->setText(message);                 // 显示提示文字
    if (m_statusTimer)                               // 定时器已创建
        m_statusTimer->start();                      // 重新计时，到点自动清空
}

/* =====================================================================
 * 会话日志（内存记录 + 导出）
 * ===================================================================== */

void Widget::appendRecord(bool isTx, const QByteArray &data)
{
    if (data.isEmpty())                              // 空数据不记录
        return;

    LogRecord record;                                // 新建一条记录
    record.time = QDateTime::currentDateTime();      // 记录时间
    record.isTx = isTx;                              // 方向
    record.data = data;                              // 原始字节

    m_logRecords.append(record);                     // 追加到列表
    m_logBytes += data.size();                       // 累计占用字节

    trimRecords();                                   // 超限就裁剪
}

void Widget::trimRecords()
{
    while (!m_logRecords.isEmpty()                   // 还有记录
           && (m_logRecords.size() > kMaxLogRecords  // 条数超限
               || m_logBytes > kMaxLogBytes)) {      // 或总字节超限
        m_logBytes -= m_logRecords.first().data.size(); // 扣掉最旧一条的字节数
        m_logRecords.removeFirst();                  // 丢弃最旧的一条
    }
}

QString Widget::formatRecordLine(const LogRecord &record, bool hex) const
{
    const QString body = hex ? SerialPortManager::bytesToHexText(record.data)  // HEX 形式
                             : QString::fromLocal8Bit(record.data);            // ASCII 形式

    return QStringLiteral("[%1] %2 %3")              // 形如 "[2026-12-24 14:03:22.481] RX AA BB"
            .arg(record.time.toString(QStringLiteral("yyyy-MM-dd hh:mm:ss.zzz")))
            .arg(record.isTx ? QStringLiteral("TX") : QStringLiteral("RX"))
            .arg(body);
}

bool Widget::exportLogToText(const QString &path, QString *error) const
{
    if (error)                                       // 调用方需要错误说明
        error->clear();                              // 先清空

    QFile file(path);                                // 目标文件
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) { // 只写 + 文本模式
        if (error)
            *error = QStringLiteral("无法写入文件：%1\n%2").arg(path, file.errorString());
        return false;                                // 导出失败
    }

    QTextStream out(&file);                          // 文本流（Qt6 默认 UTF-8 编码）
    out.setGenerateByteOrderMark(true);              // 写入 UTF-8 BOM，Windows 记事本打开中文不乱码
    for (const LogRecord &record : m_logRecords)     // 逐条渲染
        out << formatRecordLine(record, m_recvHex) << '\n'; // 按当前显示模式输出
    out.flush();                                     // 刷盘
    file.close();                                    // 显式关闭，确保落盘

    return true;                                     // 导出成功
}

QString Widget::csvField(const QString &text)
{
    QString escaped = text;                          // 拷贝一份
    escaped.replace(QLatin1Char('"'), QLatin1String("\"\"")); // 内部引号翻倍（CSV 规则）

    QString result;                                  // 结果
    result.reserve(escaped.size() + 2);              // 预分配
    result += QLatin1Char('"');                      // 字段用双引号包起来
    result += escaped;                               // 加上转义后的内容
    result += QLatin1Char('"');                      // 结尾引号
    return result;                                   // 返回
}

bool Widget::exportLogToCsv(const QString &path, QString *error) const
{
    if (error)                                       // 调用方需要错误说明
        error->clear();                              // 先清空

    QFile file(path);                                // 目标文件
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) { // 只写 + 文本模式
        if (error)
            *error = QStringLiteral("无法写入文件：%1\n%2").arg(path, file.errorString());
        return false;                                // 导出失败
    }

    QTextStream out(&file);                          // 文本流
    out.setGenerateByteOrderMark(true);              // UTF-8 BOM，Excel 打开中文不乱码
    out << QStringLiteral("时间,方向,字节数,ASCII,HEX\n"); // 表头

    for (const LogRecord &record : m_logRecords) {   // 逐条输出
        QString ascii = QString::fromLocal8Bit(record.data); // ASCII 文本
        ascii.replace(QLatin1Char('\r'), QLatin1String("\\r")); // 换行转义成字面量，保证一行一条记录
        ascii.replace(QLatin1Char('\n'), QLatin1String("\\n"));

        out << csvField(record.time.toString(QStringLiteral("yyyy-MM-dd hh:mm:ss.zzz"))) << ','
            << csvField(record.isTx ? QStringLiteral("TX") : QStringLiteral("RX")) << ','
            << record.data.size() << ','
            << csvField(ascii) << ','
            << csvField(SerialPortManager::bytesToHexText(record.data)) << '\n';
    }

    out.flush();                                     // 刷盘
    file.close();                                    // 关闭文件
    return true;                                     // 导出成功
}

void Widget::on_pushButton_4_clicked()
{
    if (m_logRecords.isEmpty()) {                    // 本次会话还没有任何收发记录
        QMessageBox::information(this, QStringLiteral("提示"),
                                 QStringLiteral("本次会话还没有收发记录，暂无日志可保存。"));
        return;                                      // 结束
    }

    const QString defaultName = QStringLiteral("串口日志_%1.txt")
                                    .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss")));
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("保存会话日志"),
                                                      defaultName,
                                                      QStringLiteral("文本文件 (*.txt);;所有文件 (*)"));
    if (path.isEmpty())                              // 用户点了取消
        return;                                      // 静默返回

    QString error;                                   // 错误说明
    if (!exportLogToText(path, &error)) {            // 导出失败
        QMessageBox::warning(this, QStringLiteral("保存失败"), error);
        return;                                      // 结束
    }

    showStatusMessage(QStringLiteral("日志已保存：%1").arg(path)); // 状态栏告知保存位置
}

void Widget::on_pushButton_csv_clicked()
{
    if (m_logRecords.isEmpty()) {                    // 没有记录
        QMessageBox::information(this, QStringLiteral("提示"),
                                 QStringLiteral("本次会话还没有收发记录，暂无数据可导出。"));
        return;                                      // 结束
    }

    const QString defaultName = QStringLiteral("串口日志_%1.csv")
                                    .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss")));
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("导出 CSV"),
                                                      defaultName,
                                                      QStringLiteral("CSV 文件 (*.csv);;所有文件 (*)"));
    if (path.isEmpty())                              // 用户点了取消
        return;                                      // 静默返回

    QString error;                                   // 错误说明
    if (!exportLogToCsv(path, &error)) {             // 导出失败
        QMessageBox::warning(this, QStringLiteral("导出失败"), error);
        return;                                      // 结束
    }

    showStatusMessage(QStringLiteral("CSV 已导出：%1").arg(path)); // 状态栏告知导出位置
}

/* =====================================================================
 * 清空 / 清零
 * ===================================================================== */

void Widget::on_clear_input_btn_clicked()
{
    ui->textEdit->clear();                           // 清空接收区显示
    m_pendingDisplay.clear();                        // 清空显示缓存
    m_rxRawBuffer.clear();                           // 清空接收缓存
    m_atLineStart = true;                            // 复位行首状态
    m_hexColumn = 0;                                 // 复位 HEX 行内计数
    showStatusMessage(QStringLiteral("接收区已清空（会话日志与计数保留，仍可导出）。"));
}

void Widget::on_pushButton_clearSend_clicked()
{
    ui->lineEdit->clear();                           // 清空发送输入框
    ui->textEdit_2->clear();                         // 清空发送记录区
    showStatusMessage(QStringLiteral("发送区已清空。"));
}

void Widget::on_pushButton_resetCount_clicked()
{
    m_rxBytes = 0;                                   // 接收计数清零
    m_txBytes = 0;                                   // 发送计数清零
    updateCountersUi();                              // 刷新标签
    showStatusMessage(QStringLiteral("收发计数已清零。"));
}

/* =====================================================================
 * 收发模式 / 开关
 * ===================================================================== */

void Widget::on_radioButton_toggled(bool checked)    // 接收 ASCII
{
    flushDisplay();                                  // 先把旧模式下的缓存刷完
    m_recvHex = !checked;                            // ASCII 选中 → 非 HEX
    m_atLineStart = true;                            // 新模式从新的一行开始
    m_hexColumn = 0;                                 // HEX 行内计数归零
}

void Widget::on_radioButton_2_toggled(bool checked)  // 接收 HEX
{
    flushDisplay();                                  // 先把旧模式下的缓存刷完
    m_recvHex = checked;                             // HEX 选中 → HEX
    m_atLineStart = true;                            // 新模式从新的一行开始
    m_hexColumn = 0;                                 // HEX 行内计数归零
}

void Widget::on_radioButton_3_toggled(bool checked)  { m_sendHex = !checked; } // 发送 ASCII
void Widget::on_radioButton_4_toggled(bool checked)  { m_sendHex = checked;  } // 发送 HEX

void Widget::on_checkBox_toggled(bool checked)   { m_stopDisplay = checked; } // 停止显示开关
void Widget::on_checkBox_2_toggled(bool checked) { m_timestamp   = checked; } // 时间戳开关
void Widget::on_checkBox_3_toggled(bool checked) { m_sendNewLine = checked; } // 发送新行开关

void Widget::on_checkBox_5_toggled(bool checked)     // 自动滚动开关
{
    m_autoScroll = checked;                          // 记录开关状态
    if (checked)                                     // 重新打开时
        ui->textEdit->moveCursor(QTextCursor::End);  // 立即跳到最新内容
}

void Widget::on_checkBox_4_toggled(bool checked)
{
    if (checked) {                                   // ---- 勾选：启动循环发送 ----
        if (!m_serial->isOpen()) {                   // 串口没开
            showStatusMessage(QStringLiteral("请先打开串口，再启用自动发送。"));
            ui->checkBox_4->setChecked(false);       // 回退勾选（会再次进入本槽的 else 分支）
            return;                                  // 不启动，避免定时器空转弹窗
        }

        bool ok = false;                             // 转换是否成功
        const int ms = ui->lineEdit_2->text().toInt(&ok); // 读取界面周期（原代码靠 30ms 定时器间接读，存在未初始化风险）
        if (!ok || ms <= 0) {                        // 周期非法（空、0、负数、字母）
            QMessageBox::warning(this, QStringLiteral("周期无效"),
                                 QStringLiteral("发送周期必须是 1~3600000 之间的整数（单位 ms）。"));
            ui->checkBox_4->setChecked(false);       // 回退勾选状态
            return;                                  // 不启动
        }

        m_autoSendTimer->start(ms);                  // 按周期启动定时器，timeout 即发送一次
        ui->lineEdit_2->setEnabled(false);           // 运行中锁定周期输入，防止歧义
        ui->pushButton_2->setEnabled(false);         // 自动发送期间禁用手动发送，避免两路数据交错
    } else {                                         // ---- 取消：停止循环发送 ----
        m_autoSendTimer->stop();                     // 停表
        ui->lineEdit_2->setEnabled(true);            // 解锁周期输入
        ui->pushButton_2->setEnabled(true);          // 恢复手动发送
    }
}

/* =====================================================================
 * 快捷指令（常用指令保存）
 * ===================================================================== */

QString Widget::quickCommandsPath() const
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation); // 系统给应用的数据目录
    if (dir.isEmpty())                               // 极少数环境拿不到
        dir = QDir::homePath() + QStringLiteral("/.orange-fire-serial"); // 退回到用户目录

    return dir + QStringLiteral("/quick_commands.json"); // 拼上文件名
}

bool Widget::saveQuickCommands(const QString &path, QString *error) const
{
    if (error)                                       // 调用方需要错误说明
        error->clear();                              // 先清空

    QJsonArray array;                                 // 指令数组
    for (int i = 0; i < ui->quickList->count(); ++i) // 遍历列表
        array.append(ui->quickList->item(i)->text()); // 逐条写入

    QJsonObject root;                                 // 根对象
    root.insert(QStringLiteral("commands"), array);   // 键名 commands
    const QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Indented); // 转成带缩进的 JSON

    const QFileInfo info(path);                       // 文件信息
    const QString dirPath = info.dir().absolutePath();// 所在目录
    if (!QDir(dirPath).exists() && !QDir().mkpath(dirPath)) { // 目录不存在就创建
        if (error)
            *error = QStringLiteral("无法创建目录：%1").arg(dirPath);
        return false;                                 // 保存失败
    }

    QFile file(path);                                 // 目标文件
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) { // 只写 + 文本模式
        if (error)
            *error = QStringLiteral("无法写入文件：%1\n%2").arg(path, file.errorString());
        return false;                                 // 保存失败
    }
    file.write(json);                                 // 写入 JSON
    file.close();                                     // 关闭文件
    return true;                                      // 保存成功
}

bool Widget::loadQuickCommands(const QString &path, QString *error)
{
    if (error)                                       // 调用方需要错误说明
        error->clear();                              // 先清空

    QFile file(path);                                 // 目标文件
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) { // 只读 + 文本模式
        if (error)
            *error = QStringLiteral("无法读取文件：%1\n%2").arg(path, file.errorString());
        return false;                                 // 载入失败
    }
    const QByteArray raw = file.readAll();            // 读入全部内容
    file.close();                                     // 关闭文件

    QJsonParseError parseError;                       // 解析错误信息
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError); // 解析 JSON
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) { // 解析失败
        if (error)
            *error = QStringLiteral("JSON 格式错误：%1").arg(parseError.errorString());
        return false;                                 // 载入失败
    }

    const QJsonArray array = doc.object().value(QStringLiteral("commands")).toArray(); // 取数组
    ui->quickList->clear();                           // 先清空列表
    for (const QJsonValue &value : array) {           // 逐条加入
        const QString text = value.toString();        // 转成字符串
        if (!text.isEmpty())                          // 非空才加
            ui->quickList->addItem(text);             // 加入列表
    }
    return true;                                      // 载入成功
}

void Widget::refreshQuickListUi()
{
    const QString path = quickCommandsPath();         // 默认保存路径
    if (!QFileInfo::exists(path))                     // 第一次运行还没有文件
        return;                                       // 正常情况，静默跳过

    QString error;                                    // 错误说明
    if (!loadQuickCommands(path, &error))             // 载入失败
        showStatusMessage(QStringLiteral("快捷指令载入失败：%1").arg(error));
}

void Widget::on_pushButton_quickAdd_clicked()
{
    const QString text = ui->lineEdit->text().trimmed(); // 取发送输入框内容
    if (text.isEmpty()) {                             // 空内容
        showStatusMessage(QStringLiteral("请先在发送输入框里输入要保存的指令。"));
        return;                                       // 不添加
    }
    if (!ui->quickList->findItems(text, Qt::MatchExactly).isEmpty()) { // 已存在相同内容
        showStatusMessage(QStringLiteral("快捷指令中已存在相同内容。"));
        return;                                       // 不重复添加
    }

    ui->quickList->addItem(text);                     // 加入列表

    QString error;                                    // 错误说明
    if (saveQuickCommands(quickCommandsPath(), &error)) // 立即保存到文件
        showStatusMessage(QStringLiteral("已添加到快捷指令并保存。"));
    else
        showStatusMessage(QStringLiteral("已添加，但保存失败：%1").arg(error));
}

void Widget::on_pushButton_quickDel_clicked()
{
    QListWidgetItem *item = ui->quickList->currentItem(); // 当前选中项
    if (!item) {                                      // 没选中
        showStatusMessage(QStringLiteral("请先选中要删除的指令。"));
        return;                                       // 不处理
    }

    delete ui->quickList->takeItem(ui->quickList->row(item)); // 从列表移除并释放

    QString error;                                    // 错误说明
    if (!saveQuickCommands(quickCommandsPath(), &error)) // 同步保存
        showStatusMessage(QStringLiteral("已删除，但保存失败：%1").arg(error));
    else
        showStatusMessage(QStringLiteral("已删除选中的快捷指令。"));
}

void Widget::on_pushButton_quickClear_clicked()
{
    if (ui->quickList->count() == 0) {                // 本来就是空的
        showStatusMessage(QStringLiteral("快捷指令列表已经是空的。"));
        return;                                       // 不处理
    }

    const QMessageBox::StandardButton answer = QMessageBox::question(
                this, QStringLiteral("确认"),
                QStringLiteral("确定要清空全部快捷指令吗？此操作不可撤销。"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes)                   // 用户点了"否"
        return;                                       // 取消

    ui->quickList->clear();                           // 清空列表

    QString error;                                    // 错误说明
    if (!saveQuickCommands(quickCommandsPath(), &error)) // 同步保存
        showStatusMessage(QStringLiteral("已清空，但保存失败：%1").arg(error));
    else
        showStatusMessage(QStringLiteral("快捷指令已全部清空。"));
}

void Widget::on_quickList_itemDoubleClicked(QListWidgetItem *item)
{
    if (!item)                                        // 空指针保护
        return;
    sendText(item->text());                           // 双击即按当前发送模式发送该指令
}
