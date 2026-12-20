# RAM-only P1 known-prefix suffix sweep

`P1PrefixSweep` is a separate, optional worker. It does **not** replace the
ranked P1 search or infer B0–B2. The operator supplies three BCD bytes in
logical crack order, a nonzero electronically read part number, and either the
table/default shuffle or an explicit six-index manual shuffle. It enumerates
all 1,000,000 B3/B4/B5 combinations in the original B3-fastest order and
translates every candidate to the actual `50 BE` wire order.

The USB dispatcher must grant the worker exclusive P1 CAN ownership, set the
connection mode, and keep the returned random session ID for `status`, `stop`,
and verified-PIN reveal. It must never offer a resume operation for this
worker. The status contains the supplied prefix and is PIN-sensitive; apply
the product's PIN reveal policy to all USB/UI responses. A module label
distinguishes same-part physical CEMs for the operator, while the worker
checks the live electronic part at start, periodically, and before accepting
a PIN. The protocol cannot distinguish two modules with the same part number
if swapped under power.

The first 32 valid candidates use 5 ms spacing, followed by 32 valid trials
at 1 ms spacing. A Fast transport fault steps down to Safe and retries the
same suffix once. Bus chatter, a Safe fault, or a changed live part stops the
run. A positive `50 B9 00` is checked before transport fault handling and
confirmed with the same wire PIN after live part revalidation. Every exit
attempts `FF C8` and releases CAN. The cap is 1,000,000 suffixes, at most
1,000,002 authorization requests, and three hours. All state is RAM-only;
this worker neither includes nor calls FRAM or NVS APIs.

The host-side C++ test exhaustively verifies the suffix bijection and wire
shuffle round trip for table and unknown parts. The firmware source also
compiles against the ESP-IDF build flags. Neither check establishes PIN
recovery on physical hardware; a successful run needs a correct supplied
logical B0–B2 prefix.
