#include "order_words.hpp"

#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <iostream>
#include <map>
#include <string>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using order_words::words;

void history(Machine& machine, const std::string& names) {
    for (const auto& id : words(names)) order_words::remember(machine, id, 1);
}

// Only the lots opened here take part. Read the general exit's fill owners
// in order. A named exit can look up an id again without adding a lot.
bool trade(Machine& machine, std::size_t names, std::size_t places,
           const std::string& openings, const std::string& expected,
           const order_words::Words& repeats = {}) {
    const auto ids = words(openings);
    machine.start();
    for (const auto& id : ids) machine.order({id, id}, Side::Buy, 1);
    machine.jump(71);
    const auto& state = machine.state();
    std::map<Ticket, std::string> owners;
    for (const auto& lot : machine.lots()) owners.emplace(lot.number, lot.id);
    if (owners.size() != ids.size() || state.seen.size() != names) {
        std::cerr << "NOT COMPARED: expected " << ids.size() << " lots and " << names
                  << " ids, got " << owners.size() << " lots and " << state.seen.size()
                  << " ids for " << openings << '\n';
        return false;
    }

    const auto before = state.name_places;
    machine.start();
    for (const auto& id : repeats) {
        machine.exit({"look", "look"}, {id}, QuantityIntent::all(), {});
        machine.cancel("look");
    }
    machine.exit({"sell", "sell"}, {}, QuantityIntent::all(), {{Price::Stop, 68}});
    order_words::Words actual;
    for (const auto& fill : machine.point(68)) actual.push_back(owners.at(fill.owner));
    if (actual.size() != ids.size()) {
        std::cerr << "NOT COMPARED: expected " << ids.size() << " fills, got "
                  << actual.size() << " for " << openings << '\n';
        return false;
    }
    if (before == places && state.name_places == places && actual == words(expected)) return true;
    std::cerr << "expected " << places << " places before and after the repeat and fills "
              << expected << "; got " << before << " then " << state.name_places
              << " places and fills " << order_words::join(actual) << '\n';
    return false;
}

bool recorded() {
    Machine m({1, 1}, order_words::lot_rank);
    // Keep the first lookup of each earlier id in order. The next distinct
    // id also performs any growth due on a repeat between readings.
    history(m, "kPXGGw yAGY5H HxBxiTS tKhoPq So1Fg pFl6e cEukPP Uw4VGpH 7gXvd0 "
               "aAGoLGR Ws7A9K EkFcRn iB6AA1 fgIhxhx onWPr qgIZt r8T8zC 5fbVKB "
               "5xmXL0 ALX7m HLsvU 3k8EiHB d9riLyW KpISxe l4FdD qk5R4 KbWfmF "
               "SWutc JpXh7J JiUzP NRaKX NGDTf z2RsT x1OYAl "
               "GUYPaxf Lryzz ImNi1s r5KCt2 Zt55mV3 D0OEtE GRhTg QdNPDF nVNOegb Do7CRQg "
               "VZHpovI ddVUBR 8U0I3 GVCbYaN mHxfSy ptrgi3f VB5buA prPWc6m j0kvtn "
               "JAQd4f iZkdiTT qTbBZXf raqbZo G9cbb "
               "zuxOhnr C2KgXkE 5zuLd38 A9pIfv 9ZB7k elGOKH CaE0RR yHMl7 3PT3J2E Tka3yu "
               "miAlDF 73PW6a8 NByNhkF j1Z4CG 3aGdalk PqKjw wZrRO0i e8HiVv4 NmMeg6 n7RBFNG "
               "uUMaNk bNjqu 3D0kZpN eX3MmVq kDrLN q9lF7 ZzfzIMk iqaPpm gF8dpc LfTS07 "
               "SRM1uvX M0GN8EY yBgbHC 6srkO FDdgj cSyOkS dpiBf45 Xqpdg ldCI5 jIwqIY "
               "Ng3mae 6Vm0E XL5sHZ5 pPy8F KSo8Ujs nH1QA XiXlls");
    if (!trade(m, 106, 256,
               "HxBxiTS VB5buA 6Vm0E 7gXvd0 elGOKH jIwqIY kPXGGw ldCI5 pPy8F XiXlls "
               "cEukPP yAGY5H r69jMu bNjqu",
               "elGOKH HxBxiTS yAGY5H kPXGGw jIwqIY XiXlls pPy8F ldCI5 r69jMu 6Vm0E "
               "7gXvd0 cEukPP VB5buA bNjqu")) return false;

    history(m, "UGDl8RK NcfHR vzYqaQw sYN8OJ7 2Tc9mR eyhnV kFM6c v3lrfYL DhrYCf dJRzM "
               "tHBFO XyG2kv XeVix2 SSxMcf DSbFi HLWNaW M9RWSm ci0VRq CFSqu 3ISViQ");
    if (!trade(m, 131, 256,
               "N0YVcWz EpTjdg 5fbVKB cEukPP vzYqaQw 8kmtJ NcfHR 7gXvd0 6A2X1dW YXPBi 2Tc9mR",
               "N0YVcWz 8kmtJ 6A2X1dW YXPBi 7gXvd0 2Tc9mR vzYqaQw NcfHR cEukPP 5fbVKB EpTjdg"))
        return false;

    history(m, "lFegBAi ig6j3p zPyIfTi HNLApxX 0g335g4");
    if (!trade(m, 141, 256,
               "YXPBi LSkDP A1UDsQc NxkSJgu pPy8F b5ze6 EkFcRn cEukPP Xqpdg GUYPaxf "
               "7gXvd0 FYMekm7 6A2X1dW",
               "b5ze6 A1UDsQc LSkDP FYMekm7 NxkSJgu 6A2X1dW pPy8F Xqpdg YXPBi 7gXvd0 "
               "EkFcRn GUYPaxf cEukPP")) return false;

    history(m, "mdt3UA 2XV6Ylx IyiAJc Hri6v TIAFo 4AFxz 9GZcuU 3idRR14 GMe2Bxo jtkxVCj "
               "uoyCKFw 7iuH1H 9KzWW uegtl yRXBbH HsXjcwy fuCXhU WvVZWVQ E7EgT jPWi3Rs "
               "h8aASaz KHrUS g5fOu2y W01rbi bcgHBM 1XFE8O UcNYi CY0WHnI oFXRv u9EPg1 "
               "DBOxYr kOPK4vL FK8n41Y fq6STEP KjEoS ybKazF Ii3Gaxo Oldx5T rcJPMt c4Mz4 "
               "ByVxZuI gDmB9sb ml2dl 1hJQgrG CmGt0 H7TQ3w EXgJEgU zgqFhZ iyaxIP1 "
               "rAm9Pj ITs0oD 76FyM VYHGA2 8zozMi PHrURW");
    if (!trade(m, 197, 512,
               "KSo8Ujs eX3MmVq kxwPZu6 LfTS07 Xqpdg dpiBf45 ldCI5 jIwqIY cEukPP 6srkO 7gXvd0 D0OEtE",
               "LfTS07 kxwPZu6 Xqpdg jIwqIY ldCI5 dpiBf45 6srkO cEukPP KSo8Ujs 7gXvd0 eX3MmVq D0OEtE"))
        return false;

    history(m, "JEwYCGV J7iRTMs LSLO9 G2sQksM O1SlV r0ckf EpdeSq 5Vtjw kR7JZI 7nhXw "
               "pDW5B sT1pU 7WRGIx ROOWq2n 73oK4Tj KInAW5h Y75H9 KdrVD PP9xRD JAxWM");
    if (!trade(m, 222, 512,
               "n9TsO jIwqIY ILLTPAm XiXlls 8kmtJ cEukPP M0GN8EY a1Pwfq 7gXvd0 j0kvtn "
               "kXCxG7 Ja1PU iyaxIP1",
               "n9TsO 8kmtJ jIwqIY XiXlls M0GN8EY j0kvtn cEukPP Ja1PU iyaxIP1 7gXvd0 "
               "kXCxG7 a1Pwfq ILLTPAm")) return false;

    history(m, "VvUKL SWffqVb NDJtz rR6XrS QMHmI dpZBT1 q4tbVB iknlB YbSl03 0oyXVGK "
               "9PnHVc pnVAMwA gpSRL iZ3Aih YEGKTN tD0Stp hIC8o Kv0gxo oaHdO U5v1T "
               "qZ9y4E VyXBb1r pvAuY HuhTmm aeNix iganoPS 7re1R FtWrV0k p9ULEW WynXe "
               "Fe2UU qcVPH BrfdvnP 74xHj wGhjXY3 MKZ95zF J1TyP vtl8itM BgQJpQ osgrzZd "
               "ApbP7 HWZBK kIyAF QsAmO DGU58g do95qvT ubqAV cZyZUX lHEEW RJiwrb "
               "Lb3Mn EJgVDic x4ZApm 1gflmS yYeZF jtAToI vpMwjO KAaIvvo X3u18g CinT0lR "
               "J9zZHib CLRr4 mKbnB 87Jd9b hvqftA Vxwjeu3 sxDMC XHBhB7Q zLDYo WRx0v "
               "iHBbhDJ 2oIzD9 oRdKz 9OEDUO ZE5TS xVgSY57 oFs9b jIp3b3D Hsz3oZe Yd57uml "
               "aeCOz yxQRBeK cdDoL 38auK iqLOKs dXkTOR3 pknAl cLAe0Dz 70jRfuO K9BM2 "
               "6fiMo14 tAmvJ gRI9iDf XtDV557 QHUv5o m411A5 cPdOOa tDfaoO DHs2R GXo61PN "
               "poO5kgR bWLnPg NIvNF1 D1huI6Y AU8z8lZ RvJlZbL rSY9P 3UV7BlN o8uY8 MwxNpFD "
               "8jTjCcl nqjTfsL lcHz7k XuqDu rORUH2u z7xTq xWGaIA aZKLI c9giLwL SjQ35oG "
               "oAFko lfmSe EDOz1T mfJq02 j1XMpQi 12KkES Jf8BWh vRI30Y Idnmw zG1Si5");
    return trade(m, 357, 512,
                 "8kmtJ nH1QA Kv0gxo 3xAOdb6 YXPBi M0GN8EY FxCk54A Ni1DTEf cEukPP LisD7Ds "
                 "yD26B4X zG1Si5 6srkO 7gXvd0",
                 "nH1QA yD26B4X LisD7Ds Ni1DTEf 8kmtJ YXPBi 6srkO M0GN8EY cEukPP zG1Si5 "
                 "7gXvd0 3xAOdb6 FxCk54A Kv0gxo");
}

bool derived() {
    Machine small({1, 1}, order_words::lot_rank);
    // derived from rule 9 :94; no TradingView reading
    // All eight start at zero. Every second id moves to the upper half.
    if (!trade(small, 8, 32, "AA AQ BB BR CC CS DD DT", "DD CC BB AA DT CS BR AQ", {"AA"}))
        return false;

    Machine wide({1, 1}, order_words::lot_rank);
    history(wide, "A B C D E F G H I J K L M N O P Q R S T U V W X Y");
    // derived from rule 9 :94; no TradingView reading
    // The next lookup grows to 64 places. JJ becomes the root at place zero.
    if (!trade(wide, 33, 64, "BB DD FF HH JJ LL NN PP", "JJ PP NN LL HH FF DD BB", {"BB"}))
        return false;

    Machine restored({1, 1}, order_words::lot_rank);
    restored.restore(wide.state());
    history(restored, "TT XX Z a b c d e f g h i j k l m");
    // derived from rule 9 :94; no TradingView reading
    // Looking up BB again splits the tree. Six stay at zero in their old
    // order, including TT and XX behind their parents. Now dd goes first.
    return trade(restored, 50, 128, "BB DD FF HH JJ LL NN PP TT XX dd",
                 "dd PP TT XX LL HH DD JJ NN FF BB", {"TT"});
}

// Rule 9, readoff-ncz-1213.md:48–52. Setup derived, not measured:
// use the recorded remainder as one step and open E6 one tick above
// trade()'s 71. Fill out 25 ids with one-step lots behind both
// leaders (RULES-v5.md:91). E11 is at 4 then 36; E25 stays at 9.
constexpr double step = 0.0001;

void peers(Machine& m) {
    for (const auto& id : words("J K L M N O P Q R S T U V W X Y j k l m n o"))
        m.order({id, id}, Side::Buy, step);
    m.order({"E11", "E11"}, Side::Buy, 0.06);
    m.order({"E25", "E25"}, Side::Buy, 0.10);
}

// The cut is due at 71. Check the width before the close fills: its own
// first sale can also split the table, but its queue is already set.
bool first_sale(Machine& m, const std::string& id, Steps left, std::size_t places,
                const std::string& first, Steps steps) {
    const auto& state = m.state();
    const auto names = state.seen;
    if (names.size() != 25 || state.name_places != 32) {
        std::cerr << "NOT COMPARED: before cutting " << id << " expected 25 ids in 32 places, got "
                  << names.size() << " in " << state.name_places << '\n';
        return false;
    }
    const auto cut = m.jump(71);
    Steps remaining = 0;
    std::map<Ticket, std::string> owners;
    for (const auto& lot : m.lots()) {
        owners.emplace(lot.number, lot.id);
        if (lot.id == id) remaining += lot.steps;
    }
    if (cut.size() != 1 || remaining != left) {
        std::cerr << "NOT COMPARED: expected one fill leaving " << left << " steps on " << id
                  << ", got " << cut.size() << " fills leaving " << remaining << '\n';
        return false;
    }
    const auto after = state.name_places;
    const bool kept = state.seen == names;
    m.start();
    m.close({"Z", "Z"}, {}, QuantityIntent::all(), true);
    const auto queued = state.name_places;
    const auto sales = m.jump(71);
    if (sales.empty() || sales.size() != owners.size()) {
        std::cerr << "NOT COMPARED: after cutting " << id << " expected " << owners.size()
                  << " sales, got " << sales.size() << '\n';
        return false;
    }
    const auto& sale = sales.front();
    const auto& actual = owners.at(sale.owner);
    if (after == places && queued == places && kept
        && sale.side == Side::Sell && actual == first && sale.steps == steps) return true;
    std::cerr << "after cutting " << id << " to " << left << " steps expected 25 ids in "
              << places << " places and " << first << " selling " << steps << " steps first; got "
              << state.seen.size() << " ids in " << after << " then " << queued << " places and "
              << actual << " trading " << sale.steps << " steps first\n";
    return false;
}

bool exit_cut(double units, Steps left, std::size_t places, const std::string& first, Steps steps) {
    Machine m({step, 1}, order_words::lot_rank);
    m.start();
    peers(m);
    m.jump(71);
    m.start();
    // Two steps, one tick higher: only E6 reaches the general stop.
    // Derived, not measured, from the one-step remainder at :50.
    m.order({"E6", "E6"}, Side::Buy, 2 * step);
    m.jump(72);
    m.start();
    m.cancel_all();
    m.exit({"X9", "X9"}, {}, QuantityIntent::units(units), {{Price::Stop, 1, true}});
    return first_sale(m, "E6", left, places, first, steps);
}

bool plain_cut() {
    Machine m({step, 1}, order_words::lot_rank);
    m.start();
    m.order({"E78", "E78"}, Side::Buy, step);
    m.jump(71);
    m.start();
    m.order({"E78", "E78"}, Side::Buy, step);
    peers(m);
    m.jump(71);
    if (m.lots().size() != 26) {
        std::cerr << "NOT COMPARED: expected 26 lots including two E78, got "
                  << m.lots().size() << '\n';
        return false;
    }
    m.start();
    m.order({"cut", "cut"}, Side::Sell, step);
    // :52 records the split with another E78 still open. One step per
    // lot and E25 first are derived, not measured, using the peers above.
    return first_sale(m, "E78", 1, 64, "E25", 1000);
}
} // namespace

int main() {
    const bool readings = recorded();
    const bool examples = derived();
    // :50 records 0.10 and 0.06. Step counts and widths are derived, not
    // measured, from the 0.0001 step and the next lookup in RULES-v5.md:93.
    const bool whole = exit_cut(2 * step, 0, 64, "E25", 1000);
    const bool partial = exit_cut(step, 1, 32, "E11", 600);
    const bool shared = plain_cut();
    return readings && examples && whole && partial && shared ? 0 : 1;
}
