// Literal current-execution acceptance. ABI caller programs are separate
// link-only fixtures; this executable deliberately exercises native behavior.
#include "native_seeded_fixture.hpp"
using namespace r4_test;

static_assert(int(NativePriceProvenance::Confirmed)==0);
static_assert(int(NativePriceProvenance::ObservedPrint)==1);
static_assert(int(NativePriceProvenance::ModeledOHLCOpen)==2);
static_assert(int(NativePriceProvenance::ModeledOHLCClose)==3);
static_assert(int(NativePriceProvenance::CarriedOpen)==4);
static_assert(int(NativePriceProvenance::AfterCalculationClose)==5);
static_assert(int(NativePriceProvenance::PartialFinalized)==6);
static_assert(int(NativePriceProvenance::Calculation)==7);
static_assert(int(NativePriceProvenance::CurrentExecution)==8);
static_assert(int(no::DriverEligibilityClass::CurrentExecution)==6);
static_assert(std::is_same_v<NativeStrategyHost,pineforge::engine_script_run_v23::NativeStrategyHost>);
static_assert(std::variant_size_v<no::ExecutionScope> == 3);
static_assert(std::variant_size_v<ex::CloseScope> == 2);

namespace {
void refusal(Host& h,no::RequestHandle target,NativeCurrentRefusal expected) {
    const auto before=h.native_continuation_hash();
    const auto preview=h.inspect_current_execution(command(target));
    CHECK(preview.refusal==expected);CHECK(!preview.settlement_readiness);
    CHECK(preview.closed_row_pnl.empty());CHECK(h.native_continuation_hash()==before);
    const auto result=h.execute_current(command(target));
    REQUIRE(std::holds_alternative<NativeCurrentRefusal>(result));
    CHECK(std::get<NativeCurrentRefusal>(result)==expected);
    CHECK(h.native_continuation_hash()==before);
}
void immediate_and_target_only() {
    Host h;no::RequestHandle queued;
    refusal(h,{},NativeCurrentRefusal::NoExecutionContext);
    h.beginning=[](Host& b){refusal(b,{},NativeCurrentRefusal::NoExecutionContext);};
    h.calculation=[&](Host& b){
        queued=put(b,tx(7,"unrelated-market"));
        auto limit=tx(9,"unrelated-limit");limit.trigger=no::Limit{101};put(b,limit);
        auto stop=tx(9,"unrelated-stop");stop.trigger=no::Stop{99};const auto stop_h=put(b,stop);
        const auto a=put(b,tx(4));
        auto child=reduce(1,"activated-child");child.owner=no::WaitForApplied{a};const auto child_h=put(b,child);
        near(b.physical_position().signed_units,0);
        const auto e=apply(b,a);near(b.physical_position().signed_units,4);
        auto trail=reduce(9,"unrelated-trail");trail.trigger=no::Trail{1,99};const auto trail_h=put(b,trail);
        CHECK(e.opened_units==4 && e.terminal);CHECK(accounts(b)==1);
        CHECK(e.cursor.point.provenance==NativePriceProvenance::CurrentExecution);
        CHECK(e.cursor.point.ordinal>e.birth().acceptance_ordinal);
        CHECK(e.effective_time_ms()>=b.native_decision_floor());
        const auto r=apply(b,put(b,reduce(1)));near(b.physical_position().signed_units,3);
        CHECK(r.closed_units==1 && r.closed_trade_count==1);CHECK(accounts(b)==2);
        auto p=b.inspect_current_execution(command(put(b,flat())));
        REQUIRE(p.settlement_readiness==ex::Status::Applied);CHECK(p.closed_row_pnl.size()==1);
        const auto f=events<no::AcceptedEvent>(b).back().definition->handle;
        p.account.current_ticket=999999;p.closed_row_pnl[0]=999999;
        const auto all=apply(b,f);near(all.current_ticket,0);near(b.physical_position().signed_units,0);
        CHECK(events<no::ExecutionAppliedEvent>(b).size()==3);CHECK(b.notified.empty());
        CHECK(all.closed_trade_count==1);refusal(b,a,NativeCurrentRefusal::NotWorking);
        b.cancel(queued);b.cancel(stop_h);b.cancel(trail_h);b.cancel(child_h);for(const auto& e:events<no::AcceptedEvent>(b))
            if(e.definition->request.label=="unrelated-limit") b.cancel(e.definition->handle);
    };
    run(h,spec(),{100});completed(h);CHECK(h.notified.size()==3);CHECK(accounts(h)==3);
    refusal(h,queued,NativeCurrentRefusal::NoExecutionContext);
}
void cutoff_and_shapes() {
    Host h;no::RequestHandle old;
    h.beginning=[&](Host& b){old=put(b,tx(1));};
    h.calculation=[&](Host& b){
        // A previous callback request may already be terminal by this bar.
        refusal(b,old,NativeCurrentRefusal::NotWorking);
        auto foreign=old;foreign.run.session_key="foreign";
        refusal(b,foreign,NativeCurrentRefusal::InvalidHandle);
        refusal(b,{},NativeCurrentRefusal::InvalidHandle);
        const auto bad_rule=put(b,tx(1));
        const auto rule_preview=b.inspect_current_execution(command(bad_rule,static_cast<NativeCurrentPriceRule>(255)));
        CHECK(rule_preview.refusal==NativeCurrentRefusal::UnsupportedRequest);CHECK(!rule_preview.settlement_readiness);b.cancel(bad_rule);
        auto priced=tx(1);priced.trigger=no::Limit{50};const auto p=put(b,priced);
        refusal(b,p,NativeCurrentRefusal::UnsupportedRequest);b.cancel(p);
        auto parent=tx(1);parent.trigger=no::Limit{50};const auto parent_h=put(b,parent);
        auto wait=reduce(1);wait.owner=no::WaitForApplied{parent_h};const auto w=put(b,wait);
        refusal(b,w,NativeCurrentRefusal::UnreadyOwner);b.cancel(w);b.cancel(parent_h);
        const auto predecessor=put(b,tx(1));const auto replaced=b.replace(predecessor,tx(2));
        REQUIRE(replaced.successor);refusal(b,predecessor,NativeCurrentRefusal::NotWorking);
        apply(b,*replaced.successor);near(b.physical_position().signed_units,3);
    };
    run(h,spec(),{100});completed(h);
}
void fifo_cutoff_lifetime(bool forward) {
    Host h;no::RequestHandle queued;uint64_t a=0,b=0,c=0;
    bool realtime_exercised=false;
    h.calculation=[&](Host& host){
        if(forward && host.native_state().phase!=NativeRunPhase::Realtime) return;
        if(forward) realtime_exercised=true;
        a=apply(host,put(host,tx(1,"A"))).ordinal;
        b=apply(host,put(host,tx(1,"B"))).ordinal;
        queued=put(host,tx(20,"outer-later"));
        CHECK(host.notified.empty());
    };
    h.notification=[&](Host& host,const no::ExecutionAppliedEvent& event){
        if(event.ordinal!=a) return;
        const auto saved_handle=event.handle();const auto saved_label=event.request().label;
        refusal(host,queued,NativeCurrentRefusal::NotAcceptedInCallback);
        c=apply(host,put(host,tx(1,"C"))).ordinal;
        near(host.physical_position().signed_units,3);CHECK(host.notified.size()==1);
        for(int i=0;i<180;++i){const auto q=put(host,tx(1,"grow-history"));host.cancel(q);}
        CHECK(event.ordinal==a);CHECK(event.handle()==saved_handle);CHECK(event.request().label==saved_label);
        host.cancel(queued);
    };
    if(!forward)run(h,spec(),{100});
    else { REQUIRE(h.configure_native(spec()).status==NativeSetupStatus::Applied);
        const Bar warmup{100,100,100,100,1,T-60000};
        REQUIRE(h.stream_begin(&warmup,1,"1","1"));CHECK(h.notified.empty());
        REQUIRE(h.stream_push_bar(Bar{100,100,100,100,1,T}));REQUIRE(h.stream_end(false)); }
    CHECK(!forward || realtime_exercised);
    completed(h);CHECK((h.notified==std::vector<uint64_t>{a,b,c}));CHECK(accounts(h)==3);
}
void unbounded_explicit() {
    Host h;h.calculation=[](Host& b){
        for(int i=0;i<70;++i){apply(b,put(b,tx(1)));apply(b,put(b,flat()));}
        CHECK(b.notified.empty());near(b.physical_position().signed_units,0);
    };
    run(h,spec(),{100});completed(h);CHECK(h.notified.size()==140);CHECK(h.rows().size()==70);
}
void prices(NativeCurrentPriceRule rule,double expected) {
    Host h;auto s=spec();s.price_tick=.1;s.slippage_ticks=2;
    h.calculation=[&](Host& b){
        auto frame=b.current_execution_point();REQUIRE(frame);
        near(frame->price,100.04);CHECK(frame->quote_kind==NativeCurrentQuoteKind::MarketDecision);
        frame->price=999999;frame->decision.coordinate.ordinal=0; // copied presentation has no authority
        const auto e=apply(b,put(b,tx(2)),rule);near(e.resolved_price,expected);
    };
    h.notification=[&](Host& b,const no::ExecutionAppliedEvent& event){
        auto frame=b.current_execution_point();REQUIRE(frame);near(frame->price,100.04);
        CHECK(frame->quote_kind==NativeCurrentQuoteKind::MarketDecision);
        if(event.opened_units>0){const auto e=apply(b,put(b,reduce(1)),rule);near(e.resolved_price,expected-.4);}
        else if(b.physical_position().signed_units>0){const auto e=apply(b,put(b,flat()),rule);near(e.resolved_price,expected-.4);}
    };
    run(h,s,{100.04});completed(h);CHECK(h.rows().size()==2);CHECK(h.notified.size()==3);
}
void ordinary_anchor() {
    Host h;auto s=spec();s.price_tick=.1;s.slippage_ticks=2;
    h.calculation=[](Host& b){put(b,tx(2));};
    h.notification=[](Host& b,const no::ExecutionAppliedEvent& e){
        auto frame=b.current_execution_point();REQUIRE(frame);
        // expectation corrected: 100.2 and 100 -> 100.24 and 100.04, because without a grid "Every booked price is the
        // raw modeled one plus the slippage" (docs/pages/native-engine.md, "Price grid"), as in 1.16.0.
        CHECK(frame->quote_kind==NativeCurrentQuoteKind::ExecutionAnchor);near(frame->price,100.24);
        if(e.opened_units>0)near(apply(b,put(b,reduce(1))).resolved_price,100.04);
        else if(b.physical_position().signed_units>0)near(apply(b,put(b,flat())).resolved_price,100.04);
    };
    run(h,s,{100.04});completed(h);CHECK(h.notified.size()==3);
}
// The ordinary and synchronous buys use the same opening quote.
void one_tick_basis() {
    for (auto grid : {NativePriceGrid::None, NativePriceGrid::QuantizeFillsAndTriggers}) {
        Host h;
        h.set_syminfo_metadata("pricescale", 1);
        auto setup = spec("one-tick-basis");
        setup.price_tick = 1;
        setup.price_grid = grid;
        setup.grid_rounding = NativeGridRounding::Directional;
        setup.slippage_ticks = 1;
        h.beginning = [](Host& b) { put(b, tx(1, "first")); };
        // expectation corrected: 11 -> 10.2 plus one tick without a grid and 11 plus one tick
        // on it, because only a grid moves the price a fill starts from, and the directional
        // rounding takes a buy up to 11 (docs/pages/native-engine.md, "Price grid").
        const double expected = grid == NativePriceGrid::None ? 10.2 + 1 : 11 + 1;
        h.calculation = [expected](Host& b) {
            const auto first = events<no::ExecutionAppliedEvent>(b);
            REQUIRE(first.size() == 1);
            CHECK(first.front().resolved_price == expected);
            CHECK(apply(b, put(b, tx(1, "second"))).resolved_price == expected);
        };
        run(h, setup, {10.2});
        completed(h);
        CHECK(h.physical_position().signed_units == 2);
    }
}

void opening_fee_counts_at_the_fill() {
    Host h;
    auto setup = spec("covered-opening", 1);
    setup.initial_capital = 100;
    setup.initial_margin_fraction = 1;
    h.calculation = [](Host& b) {
        // expectation corrected: 1 unit and 99 equity -> 0 units and 100,
        // because `required > marked_equity - ticket` refuses the fill
        // (docs/pages/native-engine.md, "Opening admission", and 1.16.0):
        // the unit needs 100, and the fee leaves 99.
        const auto result = b.execute_current(command(put(b, tx(1))));
        REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
        CHECK(std::get<no::MatchRejectedEvent>(result).reason == no::MatchRejectReason::InitialMargin);
        CHECK(b.physical_position().signed_units == 0);
        CHECK(b.native_marked_equity(100) == 100);
    };
    run(h, setup, {100});
    completed(h);
}

void ordinary_anchor_before_floor(bool interior,bool forward) {
    Host h;auto s=spec();s.price_tick=.1;s.slippage_ticks=2;
    no::RequestHandle opening,unrelated;
    std::optional<NativeCurrentPointView> anchor;
    std::vector<uint64_t> expected_notifications;
    // The notice presents the fill itself, with its slipped price, at an opening
    // print and on the way between two halts. A reply trades on it at once.
    // expectation corrected: 110, the high behind the crossing, as a market
    // decision with the time T -> the anchor of the fill at 105.2 with the
    // input's floor, because "the program hears of each fill in
    // on_native_applied before the next order is taken, also between two halts"
    // (docs/pages/native-engine.md), as in version 1.16.0.
    const double anchor_price = (interior ? 1050 + 2 : 1000 + 2) * .1;
    const double sale = (std::floor(anchor_price / .1 + .5) - 2) * .1;
    auto submit_opening=[&](Host& b){
        auto request=tx(2,"floor-opening");
        if(interior)request.trigger=no::Stop{105};
        opening=put(b,request);
    };
    if(!forward)h.beginning=submit_opening;
    auto check_anchor=[&](Host& b){
        const auto frame=b.current_execution_point();REQUIRE(frame&&anchor);
        CHECK(frame->quote_kind == NativeCurrentQuoteKind::ExecutionAnchor);
        CHECK(frame->quote_origin_ordinal==anchor->quote_origin_ordinal);
        CHECK(frame->price == anchor_price);
        CHECK(frame->decision.coordinate.effective_time_ms==T);
        CHECK(frame->decision.coordinate.source_price_time_ms==T);
        CHECK(frame->decision.coordinate.ordinal==anchor->decision.coordinate.ordinal);
        CHECK(frame->decision.coordinate.provenance==anchor->decision.coordinate.provenance);
        CHECK(frame->decision.decision_floor_ms==b.native_decision_floor());
    };
    auto current_close=[&](Host& b,const no::Request& request){
        const auto target=put(b,request);
        const auto accepted=events<no::AcceptedEvent>(b).back();
        REQUIRE(accepted.handle()==target);
        const auto floor=b.native_decision_floor();
        const auto before=b.native_continuation_hash();
        const auto preview=b.inspect_current_execution(command(target));
        CHECK(!preview.refusal);CHECK(preview.settlement_readiness==ex::Status::Applied);
        REQUIRE(preview.closed_row_pnl.size()==1);
        CHECK(b.native_continuation_hash()==before);
        const auto applied=apply(b,target);
        expected_notifications.push_back(applied.ordinal);
        CHECK(applied.cursor.point.provenance==NativePriceProvenance::CurrentExecution);
        CHECK(applied.cursor.point.ordinal>applied.birth().acceptance_ordinal);
        CHECK(applied.birth()==accepted.birth());
        // Neither the call nor its settlement goes back behind the input's floor.
        CHECK(applied.birth().decision_time_lower_bound == floor);
        CHECK(applied.effective_time_ms()>=applied.birth().decision_time_lower_bound);
        CHECK(applied.effective_time_ms()>=floor);
        CHECK(applied.effective_time_ms()==T+60000);
        CHECK(applied.cursor.point.source_price_time_ms==T);
        CHECK(applied.cursor.point.open_ms==anchor->decision.coordinate.open_ms);
        CHECK(applied.cursor.point.interval_index==anchor->decision.coordinate.interval_index);
        CHECK(applied.raw_price == anchor_price);
        CHECK(applied.resolved_price == sale);
        near(b.rows().back().pnl,preview.closed_row_pnl.front());
        CHECK(b.native_decision_floor()==floor);check_anchor(b);
        return applied;
    };
    h.notification=[&](Host& b,const no::ExecutionAppliedEvent& event){
        if(forward)CHECK(b.native_state().phase==NativeRunPhase::Realtime);
        if(event.handle()==opening){
            anchor=b.current_execution_point();REQUIRE(anchor);
            CHECK(event.effective_time_ms()==T);
            CHECK(event.effective_time_ms()<b.native_decision_floor());
            CHECK(event.cursor.point.provenance==(interior?NativePriceProvenance::Confirmed
                :NativePriceProvenance::ModeledOHLCOpen));
            if(interior)CHECK(event.cursor.t>0&&event.cursor.t<1);
            CHECK(event.resolved_price == anchor_price);
            CHECK(anchor->quote_origin_ordinal == event.ordinal);
            check_anchor(b);
            expected_notifications.push_back(event.ordinal);
            unrelated=put(b,tx(7,"floor-unrelated"));
            current_close(b,reduce(1,"floor-reduce"));
            near(b.physical_position().signed_units,1);CHECK(accounts(b)==2);
            CHECK(b.notified.size()==1);
        }else if(event.request().label=="floor-reduce"){
            check_anchor(b);current_close(b,flat("floor-flatten"));
            near(b.physical_position().signed_units,0);CHECK(accounts(b)==3);
            CHECK(b.notified.size()==2);
        }else{
            CHECK(event.request().label=="floor-flatten");check_anchor(b);
            near(b.physical_position().signed_units,0);
            // Neither explicit close grants this queued request a matching point.
            CHECK(b.cancel(unrelated).status==no::CancelStatus::Cancelled);
        }
    };
    REQUIRE(h.configure_native(s).status==NativeSetupStatus::Applied);
    const Bar bar{100,110,90,100,1,T};
    if(!forward)h.run(&bar,1);
    else{
        const Bar warmup{100,100,100,100,1,T-60000};
        REQUIRE(h.stream_begin(&warmup,1,"1","1"));CHECK(h.notified.empty());
        submit_opening(h);
        REQUIRE(h.stream_push_bar(bar));REQUIRE(h.stream_end(false));
    }
    completed(h);CHECK(h.notified==expected_notifications);
    CHECK(h.notified.size()==3);CHECK(accounts(h)==3);CHECK(h.rows().size()==2);
    near(h.physical_position().signed_units,0);
    CHECK(events<no::ExecutionAppliedEvent>(h).size()==3);
}
void nonpositive(double tick,double expected) {
    Host h;auto s=spec();s.price_tick=tick;s.slippage_ticks=1;
    h.calculation=[&](Host& b){
        apply(b,put(b,tx(1)));auto close=put(b,flat());
        auto preview=b.inspect_current_execution(command(close));CHECK(preview.settlement_readiness==ex::Status::Applied);
        near(apply(b,close).resolved_price,expected);near(b.physical_position().signed_units,0);
        // "With a size in the call the order fills at such prices"
        const auto opened=apply(b,put(b,tx(-1)));
        CHECK(opened.opened_units==-1);
        CHECK(opened.resolved_price==expected);
        CHECK(accounts(b)==3);
        put(b,tx(-1,"ordinary-nonpositive"));
    };
    run(h,s,{1});completed(h);
    const auto fills=events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size()==4);CHECK(h.notified.size()==4);
    CHECK(fills.back().resolved_price==expected);CHECK(h.physical_position().signed_units==-2);
}
void rounded_zero() {
    Host h;auto s=spec();s.price_tick=1;
    h.calculation=[](Host& b){
        // "With a size in the call the order fills at such prices"
        // expectation corrected: 0 -> 0.4 for the first buy, because without a grid only NearestTick puts
        // the quote on a tick (native_host.hpp, NativeCurrentPriceRule).
        CHECK(apply(b,put(b,tx(1))).resolved_price==.4);const auto target=put(b,flat());
        auto p=b.inspect_current_execution(command(target,NativeCurrentPriceRule::NearestTick));
        CHECK(p.settlement_readiness==ex::Status::Applied);
        near(apply(b,target,NativeCurrentPriceRule::NearestTick).resolved_price,0);
        const auto opened=apply(b,put(b,tx(1)),NativeCurrentPriceRule::NearestTick);
        CHECK(opened.resolved_price==0);CHECK(opened.opened_units==1);
    };
    run(h,s,{.4});completed(h);CHECK(accounts(h)==3);CHECK(h.rows().size()==1);
}
void limit_uses_funds_at_its_fill() {
    Host cheaper;
    auto tight = spec("first-funding");
    tight.initial_capital = 98;
    tight.initial_margin_fraction = 1;
    cheaper.calculation = [](Host& h) {
        if (h.calculations != 1) return;
        auto sale = tx(-.5, "other");
        sale.trigger = no::Stop{90};
        sale.group = no::Member{1, 1, no::GroupEffect::Cancel};
        put(h, sale);
        auto buy = tx(1, "limit");
        buy.trigger = no::Limit{96};
        buy.group = no::Member{1, 2, no::GroupEffect::Cancel};
        // expectation corrected: refused at the call -> accepted, because a
        // stated size is asked for its money at its fill
        // (docs/pages/native-engine.md, "Opening admission", and 1.16.0).
        put(h, buy);
        CHECK(h.native_working_requests().size() == 2);
    };
    REQUIRE(cheaper.configure_native(tight).status == NativeSetupStatus::Applied);
    const Bar crossing[] = {{100, 100, 100, 100, 1, T}, {95, 101, 90, 98, 1, T+60000}};
    cheaper.run(crossing, 2);
    completed(cheaper);
    // expectation corrected: -0.5 -> 1, because the buy fills at the open of
    // 95, which the 98 can pay, and its fill ends the sell stop.
    CHECK(cheaper.physical_position().signed_units == 1);
    CHECK(events<no::MatchRejectedEvent>(cheaper).empty());
    const auto ended = events<no::CancelledEvent>(cheaper);
    REQUIRE(ended.size() == 1);
    CHECK(ended.front().request().label == "other" && ended.front().reason == no::CancelReason::Group);

    Host h;
    auto s = spec("interior-limit");
    s.initial_capital = 190;
    s.initial_margin_fraction = 1;
    s.close_execution = NativeCloseExecution::NextEligiblePoint;
    h.calculation = [](Host& b) {
        if (b.calculations != 1) return;
        put(b, tx(1, "before"));
        put(b, {no::Transact{1}, "inside", "", no::Limit{96}});
    };
    REQUIRE(h.configure_native(s).status == NativeSetupStatus::Applied);
    const Bar bars[] = {{100, 100, 100, 100, 1, T}, {100, 101, 95, 98, 1, T+60000}};
    h.run(bars, 2);
    completed(h);
    // expectation corrected: 2 units -> 1 unit and a refusal, because the limit
    // is asked at its fill inside the bar, for both units: 2 * 96 = 192 does
    // not fit 190 - 4 = 186.
    const auto fills = events<no::ExecutionAppliedEvent>(h);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().resolved_price == 100);
    CHECK(h.physical_position().signed_units == 1);
    const auto refused = events<no::MatchRejectedEvent>(h);
    REQUIRE(refused.size() == 1);
    CHECK(refused.front().request().label == "inside");
    CHECK(refused.front().reason == no::MatchRejectReason::InitialMargin);
}

void initial_margin(double capital,bool equality) {
    Host h;auto s=spec();s.initial_capital=capital;s.initial_margin_fraction=1;
    h.calculation=[&](Host& b){
        b.poison_source();apply(b,put(b,tx(1)));const auto before=b.balance();
        CHECK(b.source_pnl()==std::numeric_limits<double>::max());
        const auto target = put(b, tx(-3));
        const auto preview = b.inspect_current_execution(command(target));
        CHECK(preview.settlement_readiness == ex::Status::Applied);
        const auto result = b.execute_current(command(target));
        if (!equality) {
            // expectation corrected: placement refusal -> fill refusal, because
            // a stated size is asked for its money at its fill, where the two
            // short units cost 200 (docs/pages/native-engine.md, and 1.16.0).
            REQUIRE(std::holds_alternative<no::MatchRejectedEvent>(result));
            CHECK(std::get<no::MatchRejectedEvent>(result).reason == no::MatchRejectReason::InitialMargin);
            near(b.physical_position().signed_units,1);
            near(b.balance(),before);
            CHECK(b.rows().empty());
            return;
        }
        REQUIRE(std::holds_alternative<no::ExecutionAppliedEvent>(result));
        near(b.physical_position().signed_units,-2);
        CHECK(b.source_pnl()==std::numeric_limits<double>::max());
    };
    run(h,s,{100});completed(h);CHECK(h.notified.size()==size_t(equality?2:1));
}
void preview_boundaries(int which) {
    Host h;auto s=spec();const auto huge=std::numeric_limits<double>::max();
    if(which<2)s.initial_capital=huge;
    bool preflight=false,returned=false;
    h.calculation=[&](Host& b){
        if(which<2)b.poison_net(huge);
        else {b.seed(1,0,900);if(which==2)b.poison_net(huge);else b.poison_counter();}
        auto q=which==0?flat():which==1?tx(1):flat();const auto target=put(b,q);
        const auto hash=b.native_continuation_hash();const auto rows=b.rows().size();
        const auto preview=b.inspect_current_execution(command(target));
        CHECK(!preview.refusal);CHECK(b.native_continuation_hash()==hash);CHECK(b.rows().size()==rows);
        if(which==0){CHECK(preview.settlement_readiness==ex::Status::NoEffect);
            CHECK(preview.account.status==ex::Status::NoEffect);CHECK(preview.closed_row_pnl.empty()); // moved: an overflow carries on and prints absent
            CHECK(std::isinf(preview.account.realized_balance));
            auto result=b.execute_current(command(target));CHECK(std::holds_alternative<no::NoEffectEvent>(result));}
        if(which==1){CHECK(preview.settlement_readiness==ex::Status::Applied);
            CHECK(preview.account.status==ex::Status::Applied);CHECK(preview.closed_row_pnl.empty()); // moved: an overflow carries on and prints absent
            preflight=true;throw std::runtime_error("source-preflight-first");}
        // Both checks add the finite gain to DBL_MAX; the sum overflows.
        if(which==2){CHECK(preview.settlement_readiness==ex::Status::Applied); // moved: an overflow carries on and prints absent
            CHECK(preview.account.status==ex::Status::Applied); // moved: an overflow carries on and prints absent
            CHECK(std::isinf(preview.account.realized_balance));
            REQUIRE(preview.closed_row_pnl.size()==1); // moved: an overflow carries on and prints absent
            CHECK(preview.closed_row_pnl[0]==0x1p971);b.cancel(target);}
        if(which==3){CHECK(preview.settlement_readiness==ex::Status::Applied);
            CHECK(preview.account.status==ex::Status::Applied);REQUIRE(preview.closed_row_pnl.size()==1);
            near(preview.closed_row_pnl[0],100);preflight=true;throw std::runtime_error("source-preflight-first");}
        returned=true;
    };
    // One ULP at DBL_MAX: unlike 100 it changes the sum.
    run(h,s,{which==2?0x1p971:100});
    if(which==1||which==3){CHECK(preflight&&!returned);CHECK(h.native_state().kind==NativeLifecycleKind::Failed);
        CHECK(h.native_state().failure.code==NativeFailureCode::CallbackException);CHECK(h.last_error().find("source-preflight-first")!=std::string::npos);}
    else completed(h);
    CHECK(h.rows().empty());CHECK(h.notified.empty());CHECK(accounts(h)==0);
}
void failure_boundaries(int which) {
    Host h;bool returned=false;
    h.calculation=[&](Host& b){
        if(which==0){const auto target=put(b,tx(1));b.poison_fee();
            auto preview=b.inspect_current_execution(command(target));CHECK(preview.refusal==NativeCurrentRefusal::ConfigurationMismatch);CHECK(!preview.settlement_readiness);
            b.execute_current(command(target));returned=true;}
        if(which==1){b.seed(1,0,900);b.poison_counter();const auto target=put(b,flat());
            auto p=b.inspect_current_execution(command(target));CHECK(p.settlement_readiness==ex::Status::Applied);
            b.execute_current(command(target));returned=true;}
        if(which==2){apply(b,put(b,tx(1)));b.poison_fee();} // physical commit, then failed callback projection
        if(which==3){apply(b,put(b,tx(1)));throw std::runtime_error("after physical commit");}
    };
    run(h,spec(),{100});CHECK(h.native_state().kind==NativeLifecycleKind::Failed);
    // expectation corrected (which==2): the physical commit's notification was
    // not delivered, the end-of-callback projection check failing the run first
    // -> it is delivered, and the run fails at the pump's end (Input, ordinal 0),
    // because the projection is compared per pump. An in-callback
    // execution still compares first (which==0): its own precondition.
    if(which==2){CHECK(h.native_state().failure.code==NativeFailureCode::ProjectionMismatch);
        CHECK(h.native_state().failure.operation==NativeFailureOperation::Input);
        CHECK(h.native_state().failure.ordinal==0);}
    CHECK(!returned);CHECK(h.notified.size()==size_t(which==2?1:0));CHECK(h.rows().empty());
    near(h.physical_position().signed_units,which==0?0:1);
    CHECK(accounts(h)==size_t(which>=2?1:0));
    refusal(h,{},NativeCurrentRefusal::NoExecutionContext);
    const Bar bar{100,100,100,100,1,T};h.run(&bar,1);CHECK(h.native_state().kind==NativeLifecycleKind::Failed);
}
}
int main() {
    test("limit uses funds at its fill", limit_uses_funds_at_its_fill);
    test("synchronous target only and preview nonauthority",immediate_and_target_only);
    test("phase/handle/shape/replacement",cutoff_and_shapes);
    test("FIFO and exact callback cutoff",[]{fifo_cutoff_lifetime(false);});
    test("forward FIFO event lifetime",[]{fifo_cutoff_lifetime(true);});
    test("140 explicit executions",unbounded_explicit);
    // expectation corrected: 100.2 -> 100.24, because the quote of 100.04 stays as it is (see ordinary_anchor).
    test("AsPresented inherited quote",[]{prices(NativeCurrentPriceRule::AsPresented,100.24);});
    test("one tick basis",one_tick_basis);
    test("opening fee reduces available funds",opening_fee_counts_at_the_fill);
    test("NearestTick inherited quote",[]{prices(NativeCurrentPriceRule::NearestTick,100.2);});
    test("ordinary execution anchor",ordinary_anchor);
    test("modeled-open current floor and nested anchor",[]{ordinary_anchor_before_floor(false,false);});
    test("OHLC-interior current floor and nested anchor",[]{ordinary_anchor_before_floor(true,false);});
    test("realtime modeled-open current floor and nested anchor",[]{ordinary_anchor_before_floor(false,true);});
    test("realtime OHLC-interior current floor and nested anchor",[]{ordinary_anchor_before_floor(true,true);});
    // "With a size in the call the order fills at such prices"
    // The two rows of 1.16.0: a price of 1 loses one tick of 1 or of 2 and is not rounded before.
    test("zero pure close",[]{nonpositive(1,0);});test("negative pure close",[]{nonpositive(2,-1);});
    test("round-to-zero pure close",rounded_zero);
    test("initial margin refuses the turn at its fill",[]{initial_margin(199,false);});
    test("initial margin equality",[]{initial_margin(200,true);});
    for(int i=0;i<4;++i)test("readiness/account/source-order discriminator",[=]{preview_boundaries(i);});
    for(int i=0;i<4;++i)test("pre/post physical failure and discard",[=]{failure_boundaries(i);});
    std::printf("R4 current acceptance: %d checks, %d failures\n",checks,failures);return failures?1:0;
}
