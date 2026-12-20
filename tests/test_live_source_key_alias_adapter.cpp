// Only this test executable substitutes the adapter object in the archive.
#define PINEFORGE_TEST_SOURCE_KEY_MASK 3ULL
#include "../src/source/pine_adapter.cpp"

// Use the adapter's own key so the fixture cannot silently lose its collision.
bool narrow_source_keys_match(const std::string& first, const std::string& second) {
    return pineforge::source::source_key(first, {}) == pineforge::source::source_key(second, {});
}
