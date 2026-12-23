#include "jer/redact.hpp"

#include <external_warnings.hpp>

#include <string.h>

EXTERNAL_WARNINGS_PUSH
#include <BIT_STRING.h>
#include <GeneralizedTime.h>
#include <IA5String.h>
#include <INTEGER.h>
#include <NativeEnumerated.h>
#include <NativeInteger.h>
#include <NumericString.h>
#include <OCTET_STRING.h>
#include <OPEN_TYPE.h>
#include <PrintableString.h>
#include <UTCTime.h>
#include <UTF8String.h>
#include <VisibleString.h>
#include <asn_SET_OF.h>
#include <constr_CHOICE.h>
#include <constr_SEQUENCE.h>
#include <constr_SEQUENCE_OF.h>
#include <constr_SET.h>
#include <constr_SET_OF.h>
EXTERNAL_WARNINGS_POP

namespace jer {

namespace {

struct Rules {
    RedactRule const* rules;
    size_t            count;

    NODISCARD bool match_type(asn_TYPE_descriptor_t const* td) const {
        for (size_t i = 0; i < count; i++) {
            if (rules[i].type == td && !rules[i].member) return true;
        }
        return false;
    }

    NODISCARD bool match_member(asn_TYPE_descriptor_t const* td, char const* name) const {
        for (size_t i = 0; i < count; i++) {
            if (rules[i].type == td && rules[i].member && strcmp(rules[i].member, name) == 0)
                return true;
        }
        return false;
    }
};

void* member_ptr(asn_TYPE_member_t const& element, void* base) {
    auto ptr = static_cast<char*>(base) + element.memb_offset;
    if (element.flags & ATF_POINTER) return *reinterpret_cast<void**>(ptr);
    return ptr;
}

bool is_sequence(asn_TYPE_descriptor_t const* td) {
    return td->op == &asn_OP_SEQUENCE || td->op == &asn_OP_SET;
}

bool is_choice(asn_TYPE_descriptor_t const* td) {
    return td->op == &asn_OP_CHOICE || td->op == &asn_OP_OPEN_TYPE;
}

bool is_list(asn_TYPE_descriptor_t const* td) {
    return td->op == &asn_OP_SEQUENCE_OF || td->op == &asn_OP_SET_OF;
}

bool is_character_string(asn_TYPE_descriptor_t const* td) {
    return td->op == &asn_OP_IA5String || td->op == &asn_OP_VisibleString ||
           td->op == &asn_OP_UTF8String || td->op == &asn_OP_NumericString ||
           td->op == &asn_OP_PrintableString;
}

bool is_binary_string(asn_TYPE_descriptor_t const* td) {
    return td->op == &asn_OP_OCTET_STRING || td->op == &asn_OP_BIT_STRING;
}

// Calls `callback(element, child)` for every present child of a constructed type.
template <typename Callback>
void for_each_child(asn_TYPE_descriptor_t const* td, void* ptr, Callback callback) {
    if (is_sequence(td)) {
        for (unsigned i = 0; i < td->elements_count; i++) {
            auto& element = td->elements[i];
            auto  child   = member_ptr(element, ptr);
            if (child) callback(element, child);
        }
    } else if (is_choice(td)) {
        auto specs   = static_cast<asn_CHOICE_specifics_t const*>(td->specifics);
        auto present = _fetch_present_idx(ptr, specs->pres_offset, specs->pres_size);
        if (present == 0 || present > td->elements_count) return;
        auto& element = td->elements[present - 1];
        auto  child   = member_ptr(element, ptr);
        if (child) callback(element, child);
    } else if (is_list(td)) {
        auto list = static_cast<asn_anonymous_set_*>(ptr);
        for (int i = 0; i < list->count; i++) {
            if (list->array[i]) callback(td->elements[0], list->array[i]);
        }
    }
}

// Zero if the constraint allows it, otherwise the closest bound
long placeholder(asn_TYPE_descriptor_t const* td, asn_encoding_constraints_t const* constraints) {
#if !defined(ASN_DISABLE_UPER_SUPPORT) || !defined(ASN_DISABLE_APER_SUPPORT)
    auto per = constraints ? constraints->per_constraints : nullptr;
    if (!per) per = td->encoding_constraints.per_constraints;
    if (per && (per->value.flags & (asn_per_constraint_s::APC_CONSTRAINED |
                                    asn_per_constraint_s::APC_SEMI_CONSTRAINED))) {
        if (per->value.lower_bound > 0) return static_cast<long>(per->value.lower_bound);
        if ((per->value.flags & asn_per_constraint_s::APC_CONSTRAINED) &&
            per->value.upper_bound < 0)
            return static_cast<long>(per->value.upper_bound);
    }
#else
    (void)td;
    (void)constraints;
#endif
    return 0;
}

void scrub_leaf(asn_TYPE_descriptor_t const* td, void* ptr,
                asn_encoding_constraints_t const* constraints) {
    if (td->op == &asn_OP_NativeInteger) {
        *static_cast<long*>(ptr) = placeholder(td, constraints);
    } else if (td->op == &asn_OP_NativeEnumerated) {
        auto specs = static_cast<asn_INTEGER_specifics_t const*>(td->specifics);
        if (specs && specs->map_count > 0) {
            *static_cast<long*>(ptr) = specs->value2enum[0].nat_value;
        }
    } else if (td->op == &asn_OP_INTEGER || td->op == &asn_OP_ENUMERATED) {
        auto value = static_cast<INTEGER_t*>(ptr);
        if (value->buf) memset(value->buf, 0, value->size);
    } else if (is_binary_string(td)) {
        auto value = static_cast<OCTET_STRING_t*>(ptr);
        if (value->buf) memset(value->buf, 0, value->size);
    } else if (td->op == &asn_OP_UTCTime || td->op == &asn_OP_GeneralizedTime) {
        // asn1c refuses to JER encode invalid times, so use a valid placeholder date (1970-01-01)
        auto pattern = td->op == &asn_OP_UTCTime ? "700101" : "19700101";
        auto value   = static_cast<OCTET_STRING_t*>(ptr);
        for (size_t i = 0, digit = 0; value->buf && i < value->size; i++) {
            if (value->buf[i] < '0' || value->buf[i] > '9') continue;
            auto ch       = digit < strlen(pattern) ? pattern[digit] : '0';
            value->buf[i] = static_cast<uint8_t>(ch);
            digit++;
        }
    } else if (is_character_string(td)) {
        auto value = static_cast<OCTET_STRING_t*>(ptr);
        if (value->buf) memset(value->buf, '0', value->size);
    }
}

void scrub_node(asn_TYPE_descriptor_t const* td, void* ptr,
                asn_encoding_constraints_t const* constraints) {
    if (is_sequence(td) || is_choice(td) || is_list(td)) {
        for_each_child(td, ptr, [](asn_TYPE_member_t const& element, void* child) {
            scrub_node(element.type, child, &element.encoding_constraints);
        });
    } else {
        scrub_leaf(td, ptr, constraints);
    }
}

void walk(asn_TYPE_descriptor_t const* td, void* ptr, asn_encoding_constraints_t const* constraints,
          Rules const& rules) {
    if (rules.match_type(td)) {
        scrub_node(td, ptr, constraints);
        return;
    }

    for_each_child(td, ptr, [td, &rules](asn_TYPE_member_t const& element, void* child) {
        if (rules.match_member(td, element.name)) {
            scrub_node(element.type, child, &element.encoding_constraints);
        } else {
            walk(element.type, child, &element.encoding_constraints, rules);
        }
    });
}

}  // namespace

void redact(asn_TYPE_descriptor_s const* td, void* ptr, RedactRule const* rules, size_t count) {
    if (!td || !ptr || !rules || count == 0) return;
    walk(td, ptr, nullptr, Rules{rules, count});
}

void scrub(asn_TYPE_descriptor_s const* td, void* ptr) {
    if (!td || !ptr) return;
    scrub_node(td, ptr, nullptr);
}

}  // namespace jer
