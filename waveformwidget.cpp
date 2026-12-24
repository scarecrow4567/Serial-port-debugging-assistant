#include "waveformwidget.h"                          // 包含本类声明
#include <QVBoxLayout>                             // 垂直布局：工具条在上、图表在下
#include <QHBoxLayout>                             // 水平布局：工具条内部控件横向排列
#include <QCheckBox>                               // 暂停刷新复选框
#include <QPushButton>                             // 清空曲线按钮
#include <QLabel>                                  // 提示标签
#include <QRegularExpression>                      // 正则：从文本中提取数字
#include <QtMath>                                  // qMax/qMin 等数学辅助

WaveformWidget::WaveformWidget(QWidget *parent)
    : QWidget(parent)                              // 交给 QWidget 基类完成基础初始化
{
    /* ---------- 1. 图表本体 ---------- */
    m_chart = new QChart();                        // 创建图表（稍后 setChart 时所有权移交给视图）
    m_chart->setTheme(QChart::ChartThemeDark);     // 深色主题，与主界面深灰风格统一
    m_chart->legend()->hide();                     // 只有一条曲线，隐藏图例节省空间
    m_chart->setAnimationOptions(QChart::NoAnimation); // 关闭动画：实时高频刷新时动画会拖慢渲染
    m_chart->setTitle(QStringLiteral("串口数据实时波形")); // 图表标题

    m_series = new QLineSeries();                  // 创建折线系列
    m_series->setName(QStringLiteral("串口数据"));  // 系列名称（图例已隐藏，仅语义用途）
    m_chart->addSeries(m_series);                  // 把系列挂到图表上，图表接管其内存

    m_axisX = new QValueAxis();                    // 创建 X 轴（数值轴）
    m_axisX->setTitleText(QStringLiteral("采样点")); // X 轴含义：第几个采样
    m_axisX->setLabelFormat("%.0f");               // 序号是整数，不显示小数
    m_axisX->setRange(0, kVisiblePoints);          // 初始视窗 [0, 200]
    m_chart->addAxis(m_axisX, Qt::AlignBottom);    // X 轴放底部，图表接管内存
    m_series->attachAxis(m_axisX);                 // 系列绑定 X 轴

    m_axisY = new QValueAxis();                    // 创建 Y 轴
    m_axisY->setTitleText(QStringLiteral("数值"));  // Y 轴含义：解析出的传感器数值
    m_axisY->setRange(-1, 1);                      // 初始范围，收到数据后自适应
    m_chart->addAxis(m_axisY, Qt::AlignLeft);      // Y 轴放左侧
    m_series->attachAxis(m_axisY);                 // 系列绑定 Y 轴

    m_chartView = new QChartView(m_chart);         // 创建视图并传入图表（视图接管图表内存）
    m_chartView->setRenderHint(QPainter::Antialiasing); // 抗锯齿，曲线更平滑

    /* ---------- 2. 工具条 ---------- */
    QLabel *hint = new QLabel(QStringLiteral("自动解析接收数据中的数字（换行/空格/逗号分隔，如 25.6）"), this); // 使用说明
    hint->setStyleSheet(QStringLiteral("color: rgb(220,220,220);")); // 浅灰文字适配深色背景

    m_pauseBox = new QCheckBox(QStringLiteral("暂停刷新"), this); // 暂停后不再追加新点，便于观察波形
    m_pauseBox->setStyleSheet(QStringLiteral("color: rgb(255,255,255);")); // 白色文字

    QPushButton *clearBtn = new QPushButton(QStringLiteral("清空曲线"), this); // 一键清空按钮
    clearBtn->setStyleSheet(QStringLiteral("color: rgb(255,255,255);")); // 白色文字
    connect(clearBtn, &QPushButton::clicked,       // 按钮点击信号
            this, &WaveformWidget::clearCurve);    // 绑定到清空槽

    QHBoxLayout *toolbar = new QHBoxLayout();      // 工具条水平布局
    toolbar->addWidget(hint);                      // 左侧：提示文字
    toolbar->addStretch();                         // 中间弹簧：把按钮推到右侧
    toolbar->addWidget(m_pauseBox);                // 右侧：暂停复选框
    toolbar->addWidget(clearBtn);                  // 右侧：清空按钮

    /* ---------- 3. 整体布局 ---------- */
    QVBoxLayout *root = new QVBoxLayout(this);     // 根垂直布局，父对象为 this
    root->addLayout(toolbar);                      // 第一行：工具条
    root->addWidget(m_chartView);                  // 第二行：图表（占据剩余全部空间）
}

void WaveformWidget::feedData(const QByteArray &data)
{
    if (m_pauseBox->isChecked())                   // 勾选"暂停刷新"时
        return;                                    // 丢弃新数据，画面定格

    m_buffer.append(data);                         // 新字节追加到半包缓冲尾部

    /* 拆包策略：只解析"已遇到分隔符"的完整部分，
     * 防止 "25." 和 "6\n" 分两包到达时被误解析成 25 和 6。 */
    int lastSep = -1;                              // 记录最后一个分隔符的位置
    for (int i = m_buffer.size() - 1; i >= 0; --i) { // 从尾向前扫描
        const char c = m_buffer.at(i);             // 取当前字符
        if (c == '\n' || c == '\r' || c == ' ' || c == '\t' || c == ',' || c == ';') { // 常见分隔符
            lastSep = i;                           // 找到最后一个分隔符
            break;                                 // 停止扫描
        }
    }

    QString complete;                              // 本批可安全解析的完整文本
    if (lastSep >= 0) {                            // 存在分隔符：
        complete = QString::fromLatin1(m_buffer.left(lastSep + 1)); // 取出 [0, lastSep] 的完整段
        m_buffer.remove(0, lastSep + 1);           // 从缓冲中移除已消费部分，留下半包
    } else if (m_buffer.size() > kMaxBufferSize) { // 无分隔符但缓冲超限（纯数字流兜底）
        complete = QString::fromLatin1(m_buffer);  // 整段强制解析
        m_buffer.clear();                          // 清空缓冲防止无限膨胀
    } else {
        return;                                    // 数据还不完整，等下一包
    }

    /* 用正则提取所有数字：兼容 "25.6\n"、"temp:25.6"、"1,2,3" 等格式 */
    static const QRegularExpression numRe(QStringLiteral("[-+]?\\d+(?:\\.\\d+)?")); // 整数或小数，可带正负号
    QList<double> values;                          // 本批解析出的采样值
    auto it = numRe.globalMatch(complete);         // 全局迭代匹配
    while (it.hasNext())                           // 逐个取出匹配结果
        values.append(it.next().captured(0).toDouble()); // 文本转 double 存入列表

    if (!values.isEmpty())                         // 有有效数字才更新曲线
        appendSamples(values);                     // 批量追加（一批只重算一次坐标轴，省性能）
}

void WaveformWidget::appendSamples(const QList<double> &values)
{
    for (double v : values)                        // 遍历本批每个采样值
        m_series->append(m_sampleIndex++, v);      // 以全局序号为 X、数值为 Y 追加一个点

    const int excess = m_series->count() - kMaxPoints; // 计算超出上限的点数
    if (excess > 0)                                // 超过 1000 点
        m_series->removePoints(0, excess);         // 批量删除最旧的点，内存占用恒定

    updateAxes();                                  // 刷新坐标轴范围，产生滚动效果
}

void WaveformWidget::updateAxes()
{
    const QList<QPointF> pts = m_series->points(); // 取出当前全部点（Qt6 返回 QList<QPointF>）
    const int n = pts.size();                      // 点总数

    if (n == 0) {                                  // 无数据时恢复初始视窗
        m_axisX->setRange(0, kVisiblePoints);      // X 轴 [0, 200]
        m_axisY->setRange(-1, 1);                  // Y 轴 [-1, 1]
        return;                                    // 结束
    }

    const int start = qMax(0, n - kVisiblePoints); // 只统计最近 200 个可见点的 Y 范围
    double minY = pts.at(start).y();               // 初始化最小值
    double maxY = pts.at(start).y();               // 初始化最大值
    for (int i = start; i < n; ++i) {              // 遍历可见点
        minY = qMin(minY, pts.at(i).y());          // 更新最小值
        maxY = qMax(maxY, pts.at(i).y());          // 更新最大值
    }
    if (qFuzzyCompare(minY, maxY)) {               // 曲线是水平直线时（min==max）
        minY -= 1.0;                               // 人为撑开范围，避免坐标轴退化
        maxY += 1.0;
    }
    const double margin = (maxY - minY) * 0.1;     // 上下各留 10% 边距，曲线不贴边
    m_axisY->setRange(minY - margin, maxY + margin); // 应用 Y 轴自适应范围

    const qreal xMax = qMax<qreal>(kVisiblePoints, m_sampleIndex); // 视窗右边界（不足 200 点时固定 200）
    m_axisX->setRange(xMax - kVisiblePoints, xMax); // 视窗左边界随采样推进 → 曲线向左滚动
}

void WaveformWidget::clearCurve()
{
    m_series->clear();                             // 清空全部数据点
    m_buffer.clear();                              // 清空半包缓冲
    m_sampleIndex = 0;                             // 采样序号归零
    updateAxes();                                  // 恢复初始坐标轴范围
}