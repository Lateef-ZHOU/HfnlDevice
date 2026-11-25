#pragma once
#include <QDir>
#include <filesystem>
#include <vector>
#include <string>
#include <format>
#include "WindBarbItem.h"
#include "SurfaceItem.h"
#include "Wind2DItem.h"
#include <chrono>
#include <QtQml/qqmlregistration.h>
#include "DAQChartSpecification.h"
#include "DAQFamily/AcqSaver.h"
#include "DAQFamily/DAQFrames.h"
#include <memory>
#include <array>
#include <boost/circular_buffer.hpp>
#include <QString>
#include <QUrl>
#include <QVariantMap>

#include "DAQFamily/DAQDevice.h"                  // 采集卡族两层（族基 DAQFamily + 族层 DAQDevice）
#include "PcapForm.h"
#include "HfnlRunSide.h"        // 运行侧：常量 + 收集器

// Qt 只登记具体结果元组；各项仍指向算法生成的原帧。
using HfnlProfiles = std::tuple<AcqSaver::ProfileChannel<HfnlHomRange>,
    AcqSaver::ProfileChannel<HfnlCdlRange>>;
using HfnlChannels = std::shared_ptr<const HfnlCollector::Frame>;
struct HfnlChannelsQml {
    Q_GADGET
    QML_FOREIGN(HfnlChannels)
    QML_ANONYMOUS
};
struct HfnlProfilesQml
{
    Q_GADGET
    QML_FOREIGN(HfnlProfiles)
    QML_ANONYMOUS
};

// 国实官邸：组装型号命令与页面参数；两路通道的处理、落盘与风廓线由本官邸完成。
// Qt 元对象末端：Handle、Device 与采集卡族共用这一个 QObject；析构首句先停收包再拆派生状态。
class HfnlDevice final
#ifdef Q_MOC_RUN
    : public PcapHandle // 元对象基类：唯一 QObject 来自 Handle，模板层不加 Q_OBJECT。
#else
    : public DAQDevice<PcapHandle, HfnlCollector>
#endif
{
    Q_OBJECT
    Q_PROPERTY(std::string displayName MEMBER displayName CONSTANT)
    Q_PROPERTY(std::string subtitle MEMBER subtitle CONSTANT)
    Q_PROPERTY(bool isOpen READ isOpen)
    Q_PROPERTY(QVariant holder READ qmlHolder)
    Q_PROPERTY(QVariantMap connectionParameters READ connectionParameters CONSTANT)
    QML_ELEMENT
    QML_ATTACHED(HfnlDevice)
    QML_UNCREATABLE("由对应 QML 官邸创建和拥有")
    // ── QML 面：连接、控制与绘图区按官邸模板装配 ──
    // 型号范围与初值交给 QML；可编辑设置由 QML 官邸持有，启动时交入。
    Q_PROPERTY(QVariantMap acquisitionParameters READ acquisitionParameters CONSTANT)

public:
    static HfnlDevice *qmlAttachedProperties(QObject *owner) { return new HfnlDevice(owner); }
    [[nodiscard]] QVariantMap connectionParameters() const
    {
        return PcapForm::connectionParameters();
    }

    // 图表规格从 HfnlConfig 取得，QML 据此装配；绘图器不认识设备型号。
    explicit HfnlDevice(QObject *parent)
        : DAQDevice("采集·国实双光子", "HOM/CDL", parent)
    {
        setObjectName(QStringLiteral("Hfnl")); // ASCII 标识：落盘会话目录名用
    }

    ~HfnlDevice() override { PreDestruction(); }

    [[nodiscard]] QVariantMap acquisitionParameters() const { return {{"accumMin", HfnlConfig::accumMin}, {"accumMax", HfnlConfig::accumMax},
                 {"accumDefault", HfnlConfig::accumDefault}, {"saveDirDefault", QUrl::fromLocalFile(QDir::currentPath())}}; }

    // 型号判据：累积时间须在 国实卡 的范围内，越界记录原因并返回空；不造 Collector、不发令。
    [[nodiscard]] std::optional<DAQParameters> paramsFor(int accumSec, std::optional<WorldModel> pose,
        std::optional<std::filesystem::path> saveRoot, std::string sessionDir, bool sync) const override
    {
        if (accumSec < HfnlConfig::accumMin || accumSec > HfnlConfig::accumMax)
        {
            Q_EMIT this->logMessage(std::format("累积时间 {} 秒超出本型号范围（{}~{} 秒），未启动", accumSec, HfnlConfig::accumMin, HfnlConfig::accumMax));
            return std::nullopt;
        }
        return DAQParameters(*this, accumSec, std::move(pose), std::move(saveRoot), std::move(sessionDir), sync);
    }
    // 单次数据发送完毕后硬件自动停止，没有中止命令。
    std::vector<std::vector<unsigned char>> stopCommands() const override { return {}; }
    Q_INVOKABLE [[nodiscard]] QVariantMap chartParameters() const
    {
        const auto homPlotConfiguration = DAQChartSpecification::make<HfnlHomRange, HfnlHomFrequency>(
            HfnlConfig::plt2dWsMin, HfnlConfig::plt2dWsMax, HfnlConfig::plt3dValMax);
        const auto cdlPlotConfiguration = DAQChartSpecification::make<HfnlCdlRange, HfnlCdlFrequency>(
            HfnlConfig::plt2dWsMin, HfnlConfig::plt2dWsMax, HfnlConfig::plt3dValMax);
        return {{"homPlotConfiguration", homPlotConfiguration},
                 {"cdlPlotConfiguration", cdlPlotConfiguration}};
    }

// 结果元组按通道下标排列：0 = HOM，1 = CDL。
Q_SIGNALS:
    void lockChanged(HandleCore::ResourcePhase phase) override;
    void channelsReady(const HfnlChannels &channels);
    void profilesReady(const HfnlProfiles &profiles);

public:
    // **本卡没有参数下发口**：参数下行协议目前未知，真码逆向出来之前不开这口，也不留半截接线
    // （`0xAA + 命令字 + 大端 quint16` 那套是**国耀卡的**报文格式，别抄过来）。
    // **别把两件事混为一谈**：累积时间（accumSec）该走的是**启动命令**而不是参数下发——它是
    // "启动这次采集"的参数，本该编进 buildStart，只是目前卡未实现（见 HfnlRunSide 的 accumSec_ 注）。

private:
    void onConsume(const std::shared_ptr<const HfnlCollector> &frame) override
    {
        Q_EMIT this->channelsReady(std::make_shared<const HfnlCollector::Frame>(frame->channels()));
        const auto card = this->objectName().toStdString();
        std::apply([&](const auto &...ch) {
            AcqSaver::saveWind(frame->frameTime(), card, frame->parameters, ch...);
        }, frame->channels());
        beams_.push_back(frame);
        if (!frame->parameters.sync || !beams_.full()) return;
        const auto invert = [&](auto index) {
            using Channel = std::tuple_element_t<decltype(index)::value, HfnlCollector::Frame>;
            using Range = typename Channel::RangeType;
            std::array<WindProfile::Input<Range>, WindProfile::kBeams> inputs;
            for (std::size_t beam = 0; beam < inputs.size(); ++beam)
                inputs[beam] = {beams_[beam]->parameters.pose,
                    std::get<decltype(index)::value>(beams_[beam]->channels()).radialWind};
            return AcqSaver::ProfileChannel<Range>{std::get<decltype(index)::value>(frame->channels()).name,
                WindProfile::Calc<Range>(inputs, frame->frameTime())};
        };
        HfnlProfiles profiles{invert(std::integral_constant<std::size_t, 0>{}),
                              invert(std::integral_constant<std::size_t, 1>{})};
        Q_EMIT this->profilesReady(profiles);
        std::apply([&](const auto &...ch) {
            AcqSaver::saveProfile(frame->frameTime(), card, frame->parameters, ch...);
        }, profiles);
    }

    boost::circular_buffer<std::shared_ptr<const HfnlCollector>> beams_{WindProfile::kBeams};

    void PreDestruction() noexcept final
    {
        static_assert(FinalDevice<HfnlDevice, decltype(&HfnlDevice::PreDestruction)>);
        DAQDevice::PreDestruction();
    }

// **动作对 QML 公开**：那两份 .qml 直接按名调这些槽
// （按名绑定的耦合关在型号夹内部——QML 与官邸同作者、同目录、一起改）。
public Q_SLOTS:
    bool open(const int interfaceIndex)
    {
        const auto params = PcapForm::parseParameters(*this, interfaceIndex,
            HfnlConfig::hostIPv4, HfnlConfig::hostPort, HfnlConfig::deviceIPv4, HfnlConfig::devicePort,
            HfnlConfig::deviceMAC, DAQDevice::kPcapReadTimeout, DAQDevice::kPcapKernelBufferBytes);
        // 本槽按名遮住 Handle::open；连接参数交给 Handle 本身。
        return params && PcapHandle::open(*params);
    }
    void close() { PcapHandle::close(); }
    // 模板族层不能声明元对象；本类仅提供 QML 调用所需的槽入口。
    void startTest(const int accumSec, const bool save, const QUrl &folder)
    {
        DAQDevice::startTest(accumSec, save, QDir(folder.toLocalFile()).filesystemPath(), AcqSaver::sessionDir(
            std::chrono::system_clock::now(), this->objectName().toStdString() + "Test"));
    }
    void cancelTest() noexcept { DAQDevice::cancelTest(); }

};

// 末端仅提供 Qt 入口；历史和绘制由 ChartCore 的模板实现。
class HfnlHomWindBarb
#ifdef Q_MOC_RUN
    : public WindBarbChart
#else
    : public WindBarbItem<WindProfileFrame<HfnlHomRange>>
#endif
{
    Q_OBJECT
    QML_ELEMENT
public:
    explicit HfnlHomWindBarb(QQuickItem *parent = nullptr) : WindBarbItem(parent) {}
    Q_INVOKABLE void appendProfiles(const HfnlProfiles &profiles)
    { appendColumn(std::get<0>(profiles).profile); }
};

// 末端仅提供 Qt 入口；历史和绘制由 ChartCore 的模板实现。
class HfnlCdlWindBarb
#ifdef Q_MOC_RUN
    : public WindBarbChart
#else
    : public WindBarbItem<WindProfileFrame<HfnlCdlRange>>
#endif
{
    Q_OBJECT
    QML_ELEMENT
public:
    explicit HfnlCdlWindBarb(QQuickItem *parent = nullptr) : WindBarbItem(parent) {}
    Q_INVOKABLE void appendProfiles(const HfnlProfiles &profiles)
    { appendColumn(std::get<1>(profiles).profile); }
};

// 仅适配 Qt 元对象；类型与只读份额直达绘图数值入口。
class HfnlHomSpectrum : public SurfaceItem
{
    Q_OBJECT
    QML_ELEMENT
public:
    explicit HfnlHomSpectrum(QQuickItem *parent = nullptr) : SurfaceItem(parent) {}
    Q_INVOKABLE bool setData(const HfnlChannels &channels, double low, double high)
    {
        if (!channels) return false;
        return setSpectrum(std::get<0>(*channels).denoised, low, high);
    }
};

// 仅适配 Qt 元对象；类型与只读份额直达绘图数值入口。
class HfnlHomRadialWind : public Wind2DItem
{
    Q_OBJECT
    QML_ELEMENT
public:
    explicit HfnlHomRadialWind(QQuickItem *parent = nullptr) : Wind2DItem(parent) {}
    Q_INVOKABLE void setData(const HfnlChannels &channels)
    {
        if (!channels) return;
        setRadialWind(std::get<0>(*channels).radialWind);
    }
};

// 仅适配 Qt 元对象；类型与只读份额直达绘图数值入口。
class HfnlHomCNR : public Wind2DItem
{
    Q_OBJECT
    QML_ELEMENT
public:
    explicit HfnlHomCNR(QQuickItem *parent = nullptr) : Wind2DItem(parent) {}
    Q_INVOKABLE void setData(const HfnlChannels &channels)
    {
        if (!channels) return;
        setCNR(std::get<0>(*channels).cnr);
    }
};

// 仅适配 Qt 元对象；类型与只读份额直达绘图数值入口。
class HfnlCdlSpectrum : public SurfaceItem
{
    Q_OBJECT
    QML_ELEMENT
public:
    explicit HfnlCdlSpectrum(QQuickItem *parent = nullptr) : SurfaceItem(parent) {}
    Q_INVOKABLE bool setData(const HfnlChannels &channels, double low, double high)
    {
        if (!channels) return false;
        return setSpectrum(std::get<1>(*channels).denoised, low, high);
    }
};

// 仅适配 Qt 元对象；类型与只读份额直达绘图数值入口。
class HfnlCdlRadialWind : public Wind2DItem
{
    Q_OBJECT
    QML_ELEMENT
public:
    explicit HfnlCdlRadialWind(QQuickItem *parent = nullptr) : Wind2DItem(parent) {}
    Q_INVOKABLE void setData(const HfnlChannels &channels)
    {
        if (!channels) return;
        setRadialWind(std::get<1>(*channels).radialWind);
    }
};

// 仅适配 Qt 元对象；类型与只读份额直达绘图数值入口。
class HfnlCdlCNR : public Wind2DItem
{
    Q_OBJECT
    QML_ELEMENT
public:
    explicit HfnlCdlCNR(QQuickItem *parent = nullptr) : Wind2DItem(parent) {}
    Q_INVOKABLE void setData(const HfnlChannels &channels)
    {
        if (!channels) return;
        setCNR(std::get<1>(*channels).cnr);
    }
};
