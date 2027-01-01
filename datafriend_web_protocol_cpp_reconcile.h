#pragma once
namespace reconciliation {
using DatafriendWebProtocolCppRange = DatafriendWebProtocolReconRange;
using DatafriendWebProtocolCppSummary = DatafriendWebProtocolReconSummary;
using DatafriendWebProtocolCppItem = DatafriendWebProtocolReconItem;
using DatafriendWebProtocolCppSource = DatafriendWebProtocolReconSource;
using DatafriendWebProtocolCppBytes = DatafriendWebProtocolReconBytes;
using DatafriendWebProtocolCppOutput = DatafriendWebProtocolReconOutput;
using DatafriendWebProtocolCppDifferences = DatafriendWebProtocolReconDifferences;
using DatafriendWebProtocolCppCursor = DatafriendWebProtocolReconCursor;
using DatafriendWebProtocolCppWorkspace = DatafriendWebProtocolReconWorkspace;
using DatafriendWebProtocolCppFrame = DatafriendWebProtocolReconFrame;
struct DatafriendWebProtocolCppRole {
  static constexpr auto initiator = lb_recon_role_initiator;
  static constexpr auto responder = lb_recon_role_responder;
};
struct DatafriendWebProtocolCppStatus {
  static constexpr auto complete = lb_recon_status_complete;
  static constexpr auto more = lb_recon_status_more;
  static constexpr auto output_full = lb_recon_status_output_full;
  static constexpr auto differences_full = lb_recon_status_differences_full;
  static constexpr auto invalid_input = lb_recon_status_invalid_input;
  static constexpr auto source_error = lb_recon_status_source_error;
  static constexpr auto invalid_argument = lb_recon_status_invalid_argument;
};
struct DatafriendWebProtocolCppKind {
  static constexpr auto summary = lb_recon_kind_summary;
  static constexpr auto offer = lb_recon_kind_offer;
  static constexpr auto answer = lb_recon_kind_answer;
};
constexpr size_t ID_BYTES = lb_recon_ID_BYTES;
constexpr size_t FINGERPRINT_BYTES = lb_recon_FINGERPRINT_BYTES;
constexpr size_t LEAF_IDS = lb_recon_LEAF_IDS;
constexpr size_t FANOUT = lb_recon_FANOUT;
constexpr size_t MAX_SPLIT_BYTES = lb_recon_MAX_SPLIT_BYTES;
constexpr size_t MAX_LIST_BYTES = lb_recon_MAX_LIST_BYTES;
constexpr size_t MIN_OUTPUT_CAPACITY = lb_recon_MIN_OUTPUT_CAPACITY;
inline constexpr const auto &MAGIC = lb_recon_MAGIC;
inline bool datafriend_web_protocol_cpp_valid(DatafriendWebProtocolCppRange r) {
  return datafriend_web_protocol_recon_valid(r);
}
inline bool datafriend_web_protocol_cpp_contains(DatafriendWebProtocolCppRange r, uint64_t id) {
  return datafriend_web_protocol_recon_contains(r, id);
}
inline bool datafriend_web_protocol_cpp_upper_bound(DatafriendWebProtocolCppRange r, uint64_t *out) {
  return datafriend_web_protocol_recon_upper_bound(r, out);
}
inline size_t datafriend_web_protocol_cpp_integer_bytes(uint64_t value) {
  return datafriend_web_protocol_recon_integer_bytes(value);
}
inline size_t datafriend_web_protocol_cpp_suffix_bytes(DatafriendWebProtocolCppRange r) {
  return datafriend_web_protocol_recon_suffix_bytes(r);
}
inline size_t datafriend_web_protocol_cpp_frame_size(DatafriendWebProtocolCppRange r, DatafriendWebProtocolReconKind type, size_t count = 0) {
  return datafriend_web_protocol_recon_frame_size(r, type, count);
}
inline void datafriend_web_protocol_cpp_write_integer(DatafriendWebProtocolCppOutput *out, uint64_t value, size_t width) {
  return datafriend_web_protocol_recon_write_integer(out, value, width);
}
inline void datafriend_web_protocol_cpp_write_frame(DatafriendWebProtocolCppOutput *out, DatafriendWebProtocolCppRange r, DatafriendWebProtocolReconKind type, const DatafriendWebProtocolCppItem *items, size_t count,
                        uint64_t fingerprint = 0) {
  return datafriend_web_protocol_recon_write_frame(out, r, type, items, count, fingerprint);
}
inline bool datafriend_web_protocol_cpp_take(DatafriendWebProtocolCppBytes packet, size_t *position, size_t width, uint64_t *value) {
  return datafriend_web_protocol_recon_take(packet, position, width, value);
}
inline bool datafriend_web_protocol_cpp_read_frame(DatafriendWebProtocolCppBytes packet, size_t *position, DatafriendWebProtocolCppFrame *f, DatafriendWebProtocolCppWorkspace *w,
                       uint64_t previous_high = 0) {
  return datafriend_web_protocol_recon_read_frame(packet, position, f, w, previous_high);
}
inline bool datafriend_web_protocol_cpp_read_own(DatafriendWebProtocolCppSource src, DatafriendWebProtocolCppRange r, DatafriendWebProtocolCppWorkspace *w, size_t *count) {
  return datafriend_web_protocol_recon_read_own(src, r, w, count);
}
inline bool datafriend_web_protocol_cpp_initialize_output(DatafriendWebProtocolCppOutput *out) {
  return datafriend_web_protocol_recon_initialize_output(out);
}
inline bool datafriend_web_protocol_cpp_room(const DatafriendWebProtocolCppOutput *out, size_t needed) {
  return datafriend_web_protocol_recon_room(out, needed);
}
inline DatafriendWebProtocolReconStatus datafriend_web_protocol_cpp_refine(DatafriendWebProtocolCppSource src, DatafriendWebProtocolCppRange parent, uint64_t count, DatafriendWebProtocolCppWorkspace *w, DatafriendWebProtocolCppOutput *out) {
  return datafriend_web_protocol_recon_refine(src, parent, count, w, out);
}
inline DatafriendWebProtocolReconStatus datafriend_web_protocol_cpp_begin(DatafriendWebProtocolCppSource src, DatafriendWebProtocolCppWorkspace *w, DatafriendWebProtocolCppOutput *out) {
  return datafriend_web_protocol_recon_begin(src, w, out);
}
inline DatafriendWebProtocolReconStatus datafriend_web_protocol_cpp_receive(DatafriendWebProtocolCppSource src, DatafriendWebProtocolReconRole side, DatafriendWebProtocolCppBytes packet, DatafriendWebProtocolCppCursor *at,
                               DatafriendWebProtocolCppWorkspace *w, DatafriendWebProtocolCppOutput *out, DatafriendWebProtocolCppDifferences *diff,
                               size_t work_budget = 64) {
  return datafriend_web_protocol_recon_receive(src, side, packet, at, w, out, diff, work_budget);
}
} // namespace reconciliation
