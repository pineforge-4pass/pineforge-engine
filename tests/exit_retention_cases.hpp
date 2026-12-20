// Included by test_exit_bracket_pending_entry_leg.cpp after its native fixtures.
// Read-only member access follows the existing PrivateMember test pattern.
template<class Tag, typename Tag::Type Member>
struct RetentionMember {
    friend typename Tag::Type retention_member(Tag) { return Member; }
};
