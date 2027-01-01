/* GPL-2.0. One global player. The renderer and the reader never own each other. */
#include "reader-panel.hpp"
#include "core/reader.hpp"
#include "core/bus.hpp"
#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QSignalBlocker>

namespace livestage {
namespace {
using json = nlohmann::json;

class Panel final : public QGroupBox {
public:
    Panel() : QGroupBox(QStringLiteral("弹幕播报"))
    {
        auto *layout = new QVBoxLayout(this);
        layout->setSpacing(6);
        auto *entry = new QHBoxLayout;
        layout->addLayout(entry);
        auto *open = button(entry,"打开 Livestage 直播助手","panel","在独立窗口中管理直播间、播报、模板、记录和测试。",1);
        open->setProperty("lsTone","primary");
        auto *top = new QHBoxLayout;
        layout->addLayout(top);
        auto *voice = label(QStringLiteral("音色"));
        top->addWidget(voice);
        selector = new QComboBox;
        selector->setAccessibleName(QStringLiteral("播报音色"));
        selector->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        selector->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        selector->setMinimumContentsLength(1);
        selector->setToolTip(QStringLiteral("先加载音色，或点播报设置。停播后可切换本机语音或海星女声。"));
        top->addWidget(selector,1);
        settings = button(top,"播报设置","settings","选择声音、输出设备、音量、昵称和过滤规则。与独立版共用设置。");
        auto *controls = new QHBoxLayout;
        controls->setSpacing(5);
        layout->addLayout(controls);
        toggle = button(controls,"开启播报","","只朗读已接入的真实房间。海星会将朗读文字发给 DeepSeek，并按字符计费。",3);
        toggle->setProperty("lsTone","primary");
        connect(toggle,&QPushButton::clicked,this,[this]{
            send(reader_status().value("armed",false) ? "stop" : "start");
        });
        preview = button(controls,"试听","preview","播放一句示例。海星试听也会产生费用。",2);
        skip = button(controls,"跳过","skip","结束当前这条，继续下一条。",2);
        clear = button(controls,"清空","clear","只清空待播队列，保留统计。",2);
        state = label({});
        state->setProperty("lsTone","muted");
        state->setWordWrap(true);
        layout->addWidget(state);
        warning = label({});
        warning->setProperty("lsTone","warning");
        warning->setWordWrap(true);
        layout->addWidget(warning);
        auto *line = new QHBoxLayout;
        line->setSpacing(4);
        layout->addLayout(line);
        for (int i=0;i<3;++i) {
            auto *column = new QVBoxLayout;
            column->setSpacing(2);
            auto *title = label(QString::fromUtf8(i==0 ? "已播弹幕" : i==1 ? "朗读字数" : "预估费用"));
            title->setProperty("lsTone","muted");
            column->addWidget(title);
            figures[i] = label(QStringLiteral("—"));
            auto font=figures[i]->font();
            font.setBold(true);
            figures[i]->setFont(font);
            figures[i]->setMinimumWidth(0);
            figures[i]->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
            column->addWidget(figures[i]);
            line->addLayout(column, i==2 ? 4 : 3);
        }
        button(line,"明细","usage","OBS 开播时自动分场。查看本场及历史费用、修改单价或手动开始新一场。",3);
        connect(selector,&QComboBox::activated,this,[this](int i){
            if(i<0) return;
            const auto id=selector->itemData(i).toString();
            if(id.isEmpty()) send("status");
            else { reader_command("voice",id.toStdString()); reload(); }
        });
        auto *timer = new QTimer(this);
        connect(timer,&QTimer::timeout,this,[this]{if(isVisible()) reload();});
        timer->start(320);
        reload();
    }

private:
    static QLabel *label(const QString &text)
    {
        auto *l = new QLabel(text);
        l->setTextFormat(Qt::PlainText);
        return l;
    }
    QPushButton *button(QHBoxLayout *row,const char *title,const char *command,const char *help,int stretch=0)
    {
        auto *b=new QPushButton(QString::fromUtf8(title));
        b->setToolTip(QString::fromUtf8(help));
        b->setCursor(Qt::PointingHandCursor);
        if(stretch) b->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
        row->addWidget(b,stretch);
        if(*command) connect(b,&QPushButton::clicked,this,[this,command]{send(command);});
        return b;
    }
    void send(const std::string &cmd)
    {
        reader_command(cmd);
        reload();
    }
    void reload()
    {
        const auto s=reader_status();
        bool ready=s.value("ready",false), armed=s.value("armed",false), playing=s.value("playing",false);
        bool test=s.value("previewing",false);
        const auto list=s.value("voices",json::array());
        const auto name=s.value("voice","");
        if (selector->count()==0 || list!=last || current!=name) {
            QSignalBlocker b(selector);
            last=list;
            current=name;
            selector->clear();
            if(list.empty()) {
                selector->addItem(QStringLiteral("沿用播报器设置"));
                selector->addItem(QStringLiteral("加载音色列表"));
            } else {
                for(const auto &v:list)
                    selector->addItem(QString::fromStdString(v.value("name","")),QString::fromStdString(v.value("id","")));
                selector->setCurrentIndex(selector->findData(QString::fromStdString(name)));
            }
        }
        selector->setEnabled(!armed && !playing);
        toggle->setEnabled(armed || !playing);
        toggle->setText(armed ? QStringLiteral("立即停播") : QStringLiteral("开启播报"));
        preview->setText(test ? QStringLiteral("停止") : QStringLiteral("试听"));
        preview->setEnabled(test || (!armed && !playing));
        skip->setEnabled(armed && playing);
        const auto pending=s.value("pending",0);
        clear->setEnabled(pending!=0);
        QString status;
        if (!ready) status=s.value("running",false) ? QStringLiteral("正在加载播报器…") :
            QStringLiteral("仅播已接入房间 · 海星按字计费，本机语音免费");
        else {
            status = test ? QStringLiteral("试听中") : !armed ? QStringLiteral("已停播") :
                s.value("rendering",false) ? QStringLiteral("正在合成") : playing ? QStringLiteral("正在朗读") : QStringLiteral("播报已开启");
            if(armed) {
                auto snap=json::parse(bus().status_snapshot(),nullptr,false);
                int rooms=0;
                if(snap.is_object() && snap.contains("danmaku_feeds"))
                    for(const auto &f:snap.at("danmaku_feeds"))
                        if(f.value("state","")=="connected" && !f.value("simulated",false)) ++rooms;
                status += rooms ? QStringLiteral(" · %1 路已连接 · 等待 %2 条").arg(rooms).arg(pending)
                                : QStringLiteral(" · 请在模板源勾选有效直播间");
            } else status += s.value("cloud",false) ? QStringLiteral(" · 海星按字计费") : QStringLiteral(" · 本机离线");
        }
        state->setText(status);
        auto err=s.value("error","");
        if(err.empty()) err=s.value("message","");
        QString note=QString::fromStdString(err);
        auto lost=s.value("bridgeDropped",0ULL)+s.value("dropped",0ULL);
        if(lost) note+=QStringLiteral(" 过载丢弃 %1 条").arg(lost);
        warning->setText(note);
        warning->setVisible(!note.isEmpty());
        for(int i=0;i<3;i++) {
            const auto value=!ready ? QStringLiteral("—") : i==2 ?
                QStringLiteral("¥%1").arg(s.value("cost",0.0),0,'f',s.value("cost",0.0)<0.01 && s.value("cost",0.0)>0 ? 5:2)
                : QString::number(s.value(i==0?"played":"letters",0LL));
            figures[i]->setText(value);
            figures[i]->setToolTip(i==2 && ready ? QStringLiteral("合成 %1 计费字符，含互动和试听。以账单为准。").arg(s.value("units",0LL)) : value);
        }
    }
    QComboBox *selector{};
    QPushButton *settings{}, *toggle{}, *preview{}, *skip{}, *clear{};
    QLabel *figures[3]{}, *state{}, *warning{};
    json last;
    std::string current;
};
}
QWidget *make_reader_panel() { return new Panel; }
}
