#ifndef R1_CORE_LSPROTO_H
#define R1_CORE_LSPROTO_H

/* The frames r1player and its LocalSend helper (r1send) speak on the app channel (fd 3). The frame format is the
 * Spotify helper's: spproto.h here (sp_encode, sp_decode, sp_fields, sp_next_record), spotify/src/proto.rs in
 * r1send, whose LS_* types are spotify/src/send/wire.rs's. A frame is u32 len, u8 type, u32 id
 * (little-endian), then fields separated by 0x1F and records by 0x1E; these are the types and what their payloads
 * hold (spec 4.2).
 *
 *   LS_HELLO    r1player -> helper, request: "1"; the reply is LS_OK "1", or LS_ERR with the reason the helper
 *               cannot serve ("port 53317 in use"), after which it exits.
 *   LS_OFFER    helper -> r1player, request: record 1 is alias, model, file count, total bytes; then one record
 *               per file, name (as sent) and size, at most 200 of them (the count is the real total). The reply
 *               is LS_OK (two fields: the absolute destination folder, then what becomes of a file whose name
 *               exists, "keep", "replace" or "skip"; a missing second field is keep) or LS_ERR ("declined").
 *   LS_GONE     helper -> r1player, event: the id of the OFFER the sender gave up.
 *   LS_PROGRESS helper -> r1player, event: files done (received and failed), files total, bytes done, bytes total
 *               (the totals count only the files accepted, not those skipped), the current name, files received
 *               (a PROGRESS of the first five alone is taken too); at most every 250 ms, and at each file's end.
 *   LS_DONE     helper -> r1player, event: received, failed, reason ("", "cancelled", "sender_cancelled",
 *               "card_full", "timeout" or "error"), folder, skipped (files left out because they existed; a
 *               DONE of four fields is 0). With skip and every file there, DONE comes at once: 0, 0, "", folder,
 *               the count.
 *   LS_CANCEL   r1player -> helper: stop the running transfer; no payload.
 *   LS_PEER     helper -> r1player, event: alias of a peer that registered or announced (logged only).
 */
enum { LS_HELLO = 0x01, LS_CANCEL = 0x02, LS_OK = 0x40, LS_ERR = 0x41, LS_OFFER = 0x81, LS_GONE = 0x82,
	   LS_PROGRESS = 0x83, LS_DONE = 0x84, LS_PEER = 0x85 };

#endif
