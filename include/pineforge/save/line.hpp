#pragma once
// For the engine's own use: these names can change with any version.
//
// One line names all the members of a type:
//
//     PF_SAVED(ta::RSI, rma_up, rma_down, prev_src, bar_count,
//              saved_prev_src_, saved_bar_count_);
//
// What is saved, what is loaded and the check number go by this one line. There
// is no second list. The line stands outside the class and may name private
// members: the names in an explicit instantiation are not checked for access.
//
// A member that does not come back is named with the reason:
//
//     PF_SAVED_NOT(ta::Median, sorts_, "a count of work that tests read");
//
// scripts/check_saved_members.py compares the lines with the members that the
// classes declare. It is red when a member is in neither, or in both.
//
// A class whose Kind saves the part of its base apart says so, and its own lines
// name only what it adds:
//
//     PF_SAVED_BASE(::pine::orders::Desk, order_machine::Machine);
//
// Lines stand in namespace pineforge::save, before the first save of their type.
// A type with a comma in its name needs an alias.
//
// A class can carry its line inside instead, a friend that hands the members to a
// visitor, one after the other. It can name the members of a class template, and
// more of them than PF_SAVED takes:
//
//     class Levels {
//         std::vector<double> prices_;
//         bool drawn_ = false;
//         PF_SAVED_INSIDE(Levels) {
//             visit(self.prices_);
//             // not saved: drawn_, a new run draws them again
//         }
//     };
//
// A class that is made from another one needs a line of its own. It hands on the
// members of the other one first:
//
//     PF_SAVED_INSIDE(Named) {
//         saved_members(pineforge::save::MembersOf<Levels>(), self, visit);
//         visit(self.name_);
//     }
#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

namespace pineforge::save {

template<auto... Member>
struct MemberList {};

// Every type has one function of this name. Its line gives the function a body.
// Nobody calls it: only the type of its answer is read.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnon-template-friend"
#endif
template<class T>
struct MembersOf {
    friend auto saved_members(MembersOf<T>);
};
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

template<class T, auto... Member>
struct Line {
    static_assert(sizeof(MembersOf<T>) != 0, "declares the function that gets its body here");
    friend auto saved_members(MembersOf<T>) { return MemberList<Member...>{}; }
};

template<class T>
using Members = decltype(saved_members(MembersOf<T>{}));

// Takes any member. It only stands in for a visitor where a line is looked for.
struct AnyVisitor {
    template<class Member>
    void operator()(Member&) const {}
};
template<class T, class = void>
inline constexpr bool has_line_inside = false;
template<class T>
inline constexpr bool has_line_inside<T, std::void_t<decltype(saved_members(
    MembersOf<T>{}, std::declval<T&>(), std::declval<AnyVisitor>()))>> = true;

template<class T, class = void>
inline constexpr bool has_line = has_line_inside<T>;
template<class T>
inline constexpr bool has_line<T, std::void_t<Members<T>>> = true;

template<class T, class Visit, auto... Member>
void each_member(T& object, Visit& visit, MemberList<Member...>) {
    (visit(object.*Member), ...);
}
// Hands `visit` every member of the object, in the order of its line.
template<class T, class Visit>
void each_member(T& object, Visit visit) {
    using Class = std::remove_const_t<T>;
    if constexpr (has_line_inside<Class>) saved_members(MembersOf<Class>{}, object, visit);
    else each_member(object, visit, Members<Class>{});
}
// The members that the line of a type names, for a Kind that brings them back in
// a way of its own.
template<class T, auto... Member>
auto tie_members(T& object, MemberList<Member...>) {
    return std::tie(object.*Member...);
}
template<class T>
auto tie_members(T& object) {
    return tie_members(object, Members<std::remove_const_t<T>>{});
}

// Stands for the members of T that its Kind brings back one by one.
template<class T> struct ByHand {};
template<class T>
auto tie_by_hand(T& object) {
    return tie_members(object, Members<ByHand<std::remove_const_t<T>>>{});
}

// These only prove that the named members and types exist.
template<auto Member> struct MemberNotSaved {};
template<auto... Member> struct MembersNotSaved {};
template<class T> struct TypeNotSaved {};
template<class T, class Base>
struct MadeFrom {
    static_assert(std::is_base_of_v<Base, T>, "the type is not made from this one");
};

} // namespace pineforge::save

// The line of a type.
#define PF_SAVED(Type, ...) \
    template struct ::pineforge::save::Line<Type, PF_SAVED_EACH(Type, __VA_ARGS__)>
// The line inside a class.
#define PF_SAVED_INSIDE(Type) \
    template<class Self, class Visit> \
    friend void saved_members(::pineforge::save::MembersOf<Type>, Self& self, Visit&& visit)
// The members of a type that has a Kind of its own, which brings them back. The
// Kind gets them from tie_by_hand(object). A type can have a line beside this one:
// the two count as one list.
#define PF_SAVED_BY_HAND(Type, ...) \
    template struct ::pineforge::save::Line<::pineforge::save::ByHand<Type>, PF_SAVED_EACH(Type, __VA_ARGS__)>
// A member that does not come back, and why.
#define PF_SAVED_NOT(Type, Member, Reason) \
    static_assert(sizeof(Reason) > 1, "say why this member is not saved"); \
    template struct ::pineforge::save::MemberNotSaved<&Type::Member>
// The same for several members that share a reason, which stands ahead of them.
#define PF_SAVED_NONE(Type, Reason, ...) \
    static_assert(sizeof(Reason) > 1, "say why these members are not saved"); \
    template struct ::pineforge::save::MembersNotSaved<PF_SAVED_EACH(Type, __VA_ARGS__)>
// What a type has from this base is saved by the line of the base.
#define PF_SAVED_BASE(Type, Base) \
    template struct ::pineforge::save::MadeFrom<Type, Base>
// A type that no saved object holds, and why.
#define PF_NEVER_SAVED(Type, Reason) \
    static_assert(sizeof(Reason) > 1, "say why this type is never saved"); \
    template struct ::pineforge::save::TypeNotSaved<Type>

// PF_SAVED_EACH(T, a, b, c) is &T::a, &T::b, &T::c for up to 128 members.
#define PF_SAVED_EACH(T, ...) PF_SAVED_COUNTED(__VA_ARGS__, \
    PF_SAVED_128, PF_SAVED_127, PF_SAVED_126, PF_SAVED_125, PF_SAVED_124, PF_SAVED_123, PF_SAVED_122, PF_SAVED_121, \
    PF_SAVED_120, PF_SAVED_119, PF_SAVED_118, PF_SAVED_117, PF_SAVED_116, PF_SAVED_115, PF_SAVED_114, PF_SAVED_113, \
    PF_SAVED_112, PF_SAVED_111, PF_SAVED_110, PF_SAVED_109, PF_SAVED_108, PF_SAVED_107, PF_SAVED_106, PF_SAVED_105, \
    PF_SAVED_104, PF_SAVED_103, PF_SAVED_102, PF_SAVED_101, PF_SAVED_100, PF_SAVED_99, PF_SAVED_98, PF_SAVED_97, \
    PF_SAVED_96, PF_SAVED_95, PF_SAVED_94, PF_SAVED_93, PF_SAVED_92, PF_SAVED_91, PF_SAVED_90, PF_SAVED_89, \
    PF_SAVED_88, PF_SAVED_87, PF_SAVED_86, PF_SAVED_85, PF_SAVED_84, PF_SAVED_83, PF_SAVED_82, PF_SAVED_81, \
    PF_SAVED_80, PF_SAVED_79, PF_SAVED_78, PF_SAVED_77, PF_SAVED_76, PF_SAVED_75, PF_SAVED_74, PF_SAVED_73, \
    PF_SAVED_72, PF_SAVED_71, PF_SAVED_70, PF_SAVED_69, PF_SAVED_68, PF_SAVED_67, PF_SAVED_66, PF_SAVED_65, \
    PF_SAVED_64, PF_SAVED_63, PF_SAVED_62, PF_SAVED_61, PF_SAVED_60, PF_SAVED_59, PF_SAVED_58, PF_SAVED_57, \
    PF_SAVED_56, PF_SAVED_55, PF_SAVED_54, PF_SAVED_53, PF_SAVED_52, PF_SAVED_51, PF_SAVED_50, PF_SAVED_49, \
    PF_SAVED_48, PF_SAVED_47, PF_SAVED_46, PF_SAVED_45, PF_SAVED_44, PF_SAVED_43, PF_SAVED_42, PF_SAVED_41, \
    PF_SAVED_40, PF_SAVED_39, PF_SAVED_38, PF_SAVED_37, PF_SAVED_36, PF_SAVED_35, PF_SAVED_34, PF_SAVED_33, \
    PF_SAVED_32, PF_SAVED_31, PF_SAVED_30, PF_SAVED_29, PF_SAVED_28, PF_SAVED_27, PF_SAVED_26, PF_SAVED_25, \
    PF_SAVED_24, PF_SAVED_23, PF_SAVED_22, PF_SAVED_21, PF_SAVED_20, PF_SAVED_19, PF_SAVED_18, PF_SAVED_17, \
    PF_SAVED_16, PF_SAVED_15, PF_SAVED_14, PF_SAVED_13, PF_SAVED_12, PF_SAVED_11, PF_SAVED_10, PF_SAVED_9, \
    PF_SAVED_8, PF_SAVED_7, PF_SAVED_6, PF_SAVED_5, PF_SAVED_4, PF_SAVED_3, PF_SAVED_2, PF_SAVED_1, 0)(T, __VA_ARGS__)
#define PF_SAVED_COUNTED( \
    a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, \
    a17, a18, a19, a20, a21, a22, a23, a24, a25, a26, a27, a28, a29, a30, a31, a32, \
    a33, a34, a35, a36, a37, a38, a39, a40, a41, a42, a43, a44, a45, a46, a47, a48, \
    a49, a50, a51, a52, a53, a54, a55, a56, a57, a58, a59, a60, a61, a62, a63, a64, \
    a65, a66, a67, a68, a69, a70, a71, a72, a73, a74, a75, a76, a77, a78, a79, a80, \
    a81, a82, a83, a84, a85, a86, a87, a88, a89, a90, a91, a92, a93, a94, a95, a96, \
    a97, a98, a99, a100, a101, a102, a103, a104, a105, a106, a107, a108, a109, a110, a111, a112, \
    a113, a114, a115, a116, a117, a118, a119, a120, a121, a122, a123, a124, a125, a126, a127, a128, Chosen, ...) Chosen

#define PF_SAVED_1(T, a) &T::a
#define PF_SAVED_2(T, a, ...) &T::a, PF_SAVED_1(T, __VA_ARGS__)
#define PF_SAVED_3(T, a, ...) &T::a, PF_SAVED_2(T, __VA_ARGS__)
#define PF_SAVED_4(T, a, ...) &T::a, PF_SAVED_3(T, __VA_ARGS__)
#define PF_SAVED_5(T, a, ...) &T::a, PF_SAVED_4(T, __VA_ARGS__)
#define PF_SAVED_6(T, a, ...) &T::a, PF_SAVED_5(T, __VA_ARGS__)
#define PF_SAVED_7(T, a, ...) &T::a, PF_SAVED_6(T, __VA_ARGS__)
#define PF_SAVED_8(T, a, ...) &T::a, PF_SAVED_7(T, __VA_ARGS__)
#define PF_SAVED_9(T, a, ...) &T::a, PF_SAVED_8(T, __VA_ARGS__)
#define PF_SAVED_10(T, a, ...) &T::a, PF_SAVED_9(T, __VA_ARGS__)
#define PF_SAVED_11(T, a, ...) &T::a, PF_SAVED_10(T, __VA_ARGS__)
#define PF_SAVED_12(T, a, ...) &T::a, PF_SAVED_11(T, __VA_ARGS__)
#define PF_SAVED_13(T, a, ...) &T::a, PF_SAVED_12(T, __VA_ARGS__)
#define PF_SAVED_14(T, a, ...) &T::a, PF_SAVED_13(T, __VA_ARGS__)
#define PF_SAVED_15(T, a, ...) &T::a, PF_SAVED_14(T, __VA_ARGS__)
#define PF_SAVED_16(T, a, ...) &T::a, PF_SAVED_15(T, __VA_ARGS__)
#define PF_SAVED_17(T, a, ...) &T::a, PF_SAVED_16(T, __VA_ARGS__)
#define PF_SAVED_18(T, a, ...) &T::a, PF_SAVED_17(T, __VA_ARGS__)
#define PF_SAVED_19(T, a, ...) &T::a, PF_SAVED_18(T, __VA_ARGS__)
#define PF_SAVED_20(T, a, ...) &T::a, PF_SAVED_19(T, __VA_ARGS__)
#define PF_SAVED_21(T, a, ...) &T::a, PF_SAVED_20(T, __VA_ARGS__)
#define PF_SAVED_22(T, a, ...) &T::a, PF_SAVED_21(T, __VA_ARGS__)
#define PF_SAVED_23(T, a, ...) &T::a, PF_SAVED_22(T, __VA_ARGS__)
#define PF_SAVED_24(T, a, ...) &T::a, PF_SAVED_23(T, __VA_ARGS__)
#define PF_SAVED_25(T, a, ...) &T::a, PF_SAVED_24(T, __VA_ARGS__)
#define PF_SAVED_26(T, a, ...) &T::a, PF_SAVED_25(T, __VA_ARGS__)
#define PF_SAVED_27(T, a, ...) &T::a, PF_SAVED_26(T, __VA_ARGS__)
#define PF_SAVED_28(T, a, ...) &T::a, PF_SAVED_27(T, __VA_ARGS__)
#define PF_SAVED_29(T, a, ...) &T::a, PF_SAVED_28(T, __VA_ARGS__)
#define PF_SAVED_30(T, a, ...) &T::a, PF_SAVED_29(T, __VA_ARGS__)
#define PF_SAVED_31(T, a, ...) &T::a, PF_SAVED_30(T, __VA_ARGS__)
#define PF_SAVED_32(T, a, ...) &T::a, PF_SAVED_31(T, __VA_ARGS__)
#define PF_SAVED_33(T, a, ...) &T::a, PF_SAVED_32(T, __VA_ARGS__)
#define PF_SAVED_34(T, a, ...) &T::a, PF_SAVED_33(T, __VA_ARGS__)
#define PF_SAVED_35(T, a, ...) &T::a, PF_SAVED_34(T, __VA_ARGS__)
#define PF_SAVED_36(T, a, ...) &T::a, PF_SAVED_35(T, __VA_ARGS__)
#define PF_SAVED_37(T, a, ...) &T::a, PF_SAVED_36(T, __VA_ARGS__)
#define PF_SAVED_38(T, a, ...) &T::a, PF_SAVED_37(T, __VA_ARGS__)
#define PF_SAVED_39(T, a, ...) &T::a, PF_SAVED_38(T, __VA_ARGS__)
#define PF_SAVED_40(T, a, ...) &T::a, PF_SAVED_39(T, __VA_ARGS__)
#define PF_SAVED_41(T, a, ...) &T::a, PF_SAVED_40(T, __VA_ARGS__)
#define PF_SAVED_42(T, a, ...) &T::a, PF_SAVED_41(T, __VA_ARGS__)
#define PF_SAVED_43(T, a, ...) &T::a, PF_SAVED_42(T, __VA_ARGS__)
#define PF_SAVED_44(T, a, ...) &T::a, PF_SAVED_43(T, __VA_ARGS__)
#define PF_SAVED_45(T, a, ...) &T::a, PF_SAVED_44(T, __VA_ARGS__)
#define PF_SAVED_46(T, a, ...) &T::a, PF_SAVED_45(T, __VA_ARGS__)
#define PF_SAVED_47(T, a, ...) &T::a, PF_SAVED_46(T, __VA_ARGS__)
#define PF_SAVED_48(T, a, ...) &T::a, PF_SAVED_47(T, __VA_ARGS__)
#define PF_SAVED_49(T, a, ...) &T::a, PF_SAVED_48(T, __VA_ARGS__)
#define PF_SAVED_50(T, a, ...) &T::a, PF_SAVED_49(T, __VA_ARGS__)
#define PF_SAVED_51(T, a, ...) &T::a, PF_SAVED_50(T, __VA_ARGS__)
#define PF_SAVED_52(T, a, ...) &T::a, PF_SAVED_51(T, __VA_ARGS__)
#define PF_SAVED_53(T, a, ...) &T::a, PF_SAVED_52(T, __VA_ARGS__)
#define PF_SAVED_54(T, a, ...) &T::a, PF_SAVED_53(T, __VA_ARGS__)
#define PF_SAVED_55(T, a, ...) &T::a, PF_SAVED_54(T, __VA_ARGS__)
#define PF_SAVED_56(T, a, ...) &T::a, PF_SAVED_55(T, __VA_ARGS__)
#define PF_SAVED_57(T, a, ...) &T::a, PF_SAVED_56(T, __VA_ARGS__)
#define PF_SAVED_58(T, a, ...) &T::a, PF_SAVED_57(T, __VA_ARGS__)
#define PF_SAVED_59(T, a, ...) &T::a, PF_SAVED_58(T, __VA_ARGS__)
#define PF_SAVED_60(T, a, ...) &T::a, PF_SAVED_59(T, __VA_ARGS__)
#define PF_SAVED_61(T, a, ...) &T::a, PF_SAVED_60(T, __VA_ARGS__)
#define PF_SAVED_62(T, a, ...) &T::a, PF_SAVED_61(T, __VA_ARGS__)
#define PF_SAVED_63(T, a, ...) &T::a, PF_SAVED_62(T, __VA_ARGS__)
#define PF_SAVED_64(T, a, ...) &T::a, PF_SAVED_63(T, __VA_ARGS__)
#define PF_SAVED_65(T, a, ...) &T::a, PF_SAVED_64(T, __VA_ARGS__)
#define PF_SAVED_66(T, a, ...) &T::a, PF_SAVED_65(T, __VA_ARGS__)
#define PF_SAVED_67(T, a, ...) &T::a, PF_SAVED_66(T, __VA_ARGS__)
#define PF_SAVED_68(T, a, ...) &T::a, PF_SAVED_67(T, __VA_ARGS__)
#define PF_SAVED_69(T, a, ...) &T::a, PF_SAVED_68(T, __VA_ARGS__)
#define PF_SAVED_70(T, a, ...) &T::a, PF_SAVED_69(T, __VA_ARGS__)
#define PF_SAVED_71(T, a, ...) &T::a, PF_SAVED_70(T, __VA_ARGS__)
#define PF_SAVED_72(T, a, ...) &T::a, PF_SAVED_71(T, __VA_ARGS__)
#define PF_SAVED_73(T, a, ...) &T::a, PF_SAVED_72(T, __VA_ARGS__)
#define PF_SAVED_74(T, a, ...) &T::a, PF_SAVED_73(T, __VA_ARGS__)
#define PF_SAVED_75(T, a, ...) &T::a, PF_SAVED_74(T, __VA_ARGS__)
#define PF_SAVED_76(T, a, ...) &T::a, PF_SAVED_75(T, __VA_ARGS__)
#define PF_SAVED_77(T, a, ...) &T::a, PF_SAVED_76(T, __VA_ARGS__)
#define PF_SAVED_78(T, a, ...) &T::a, PF_SAVED_77(T, __VA_ARGS__)
#define PF_SAVED_79(T, a, ...) &T::a, PF_SAVED_78(T, __VA_ARGS__)
#define PF_SAVED_80(T, a, ...) &T::a, PF_SAVED_79(T, __VA_ARGS__)
#define PF_SAVED_81(T, a, ...) &T::a, PF_SAVED_80(T, __VA_ARGS__)
#define PF_SAVED_82(T, a, ...) &T::a, PF_SAVED_81(T, __VA_ARGS__)
#define PF_SAVED_83(T, a, ...) &T::a, PF_SAVED_82(T, __VA_ARGS__)
#define PF_SAVED_84(T, a, ...) &T::a, PF_SAVED_83(T, __VA_ARGS__)
#define PF_SAVED_85(T, a, ...) &T::a, PF_SAVED_84(T, __VA_ARGS__)
#define PF_SAVED_86(T, a, ...) &T::a, PF_SAVED_85(T, __VA_ARGS__)
#define PF_SAVED_87(T, a, ...) &T::a, PF_SAVED_86(T, __VA_ARGS__)
#define PF_SAVED_88(T, a, ...) &T::a, PF_SAVED_87(T, __VA_ARGS__)
#define PF_SAVED_89(T, a, ...) &T::a, PF_SAVED_88(T, __VA_ARGS__)
#define PF_SAVED_90(T, a, ...) &T::a, PF_SAVED_89(T, __VA_ARGS__)
#define PF_SAVED_91(T, a, ...) &T::a, PF_SAVED_90(T, __VA_ARGS__)
#define PF_SAVED_92(T, a, ...) &T::a, PF_SAVED_91(T, __VA_ARGS__)
#define PF_SAVED_93(T, a, ...) &T::a, PF_SAVED_92(T, __VA_ARGS__)
#define PF_SAVED_94(T, a, ...) &T::a, PF_SAVED_93(T, __VA_ARGS__)
#define PF_SAVED_95(T, a, ...) &T::a, PF_SAVED_94(T, __VA_ARGS__)
#define PF_SAVED_96(T, a, ...) &T::a, PF_SAVED_95(T, __VA_ARGS__)
#define PF_SAVED_97(T, a, ...) &T::a, PF_SAVED_96(T, __VA_ARGS__)
#define PF_SAVED_98(T, a, ...) &T::a, PF_SAVED_97(T, __VA_ARGS__)
#define PF_SAVED_99(T, a, ...) &T::a, PF_SAVED_98(T, __VA_ARGS__)
#define PF_SAVED_100(T, a, ...) &T::a, PF_SAVED_99(T, __VA_ARGS__)
#define PF_SAVED_101(T, a, ...) &T::a, PF_SAVED_100(T, __VA_ARGS__)
#define PF_SAVED_102(T, a, ...) &T::a, PF_SAVED_101(T, __VA_ARGS__)
#define PF_SAVED_103(T, a, ...) &T::a, PF_SAVED_102(T, __VA_ARGS__)
#define PF_SAVED_104(T, a, ...) &T::a, PF_SAVED_103(T, __VA_ARGS__)
#define PF_SAVED_105(T, a, ...) &T::a, PF_SAVED_104(T, __VA_ARGS__)
#define PF_SAVED_106(T, a, ...) &T::a, PF_SAVED_105(T, __VA_ARGS__)
#define PF_SAVED_107(T, a, ...) &T::a, PF_SAVED_106(T, __VA_ARGS__)
#define PF_SAVED_108(T, a, ...) &T::a, PF_SAVED_107(T, __VA_ARGS__)
#define PF_SAVED_109(T, a, ...) &T::a, PF_SAVED_108(T, __VA_ARGS__)
#define PF_SAVED_110(T, a, ...) &T::a, PF_SAVED_109(T, __VA_ARGS__)
#define PF_SAVED_111(T, a, ...) &T::a, PF_SAVED_110(T, __VA_ARGS__)
#define PF_SAVED_112(T, a, ...) &T::a, PF_SAVED_111(T, __VA_ARGS__)
#define PF_SAVED_113(T, a, ...) &T::a, PF_SAVED_112(T, __VA_ARGS__)
#define PF_SAVED_114(T, a, ...) &T::a, PF_SAVED_113(T, __VA_ARGS__)
#define PF_SAVED_115(T, a, ...) &T::a, PF_SAVED_114(T, __VA_ARGS__)
#define PF_SAVED_116(T, a, ...) &T::a, PF_SAVED_115(T, __VA_ARGS__)
#define PF_SAVED_117(T, a, ...) &T::a, PF_SAVED_116(T, __VA_ARGS__)
#define PF_SAVED_118(T, a, ...) &T::a, PF_SAVED_117(T, __VA_ARGS__)
#define PF_SAVED_119(T, a, ...) &T::a, PF_SAVED_118(T, __VA_ARGS__)
#define PF_SAVED_120(T, a, ...) &T::a, PF_SAVED_119(T, __VA_ARGS__)
#define PF_SAVED_121(T, a, ...) &T::a, PF_SAVED_120(T, __VA_ARGS__)
#define PF_SAVED_122(T, a, ...) &T::a, PF_SAVED_121(T, __VA_ARGS__)
#define PF_SAVED_123(T, a, ...) &T::a, PF_SAVED_122(T, __VA_ARGS__)
#define PF_SAVED_124(T, a, ...) &T::a, PF_SAVED_123(T, __VA_ARGS__)
#define PF_SAVED_125(T, a, ...) &T::a, PF_SAVED_124(T, __VA_ARGS__)
#define PF_SAVED_126(T, a, ...) &T::a, PF_SAVED_125(T, __VA_ARGS__)
#define PF_SAVED_127(T, a, ...) &T::a, PF_SAVED_126(T, __VA_ARGS__)
#define PF_SAVED_128(T, a, ...) &T::a, PF_SAVED_127(T, __VA_ARGS__)
