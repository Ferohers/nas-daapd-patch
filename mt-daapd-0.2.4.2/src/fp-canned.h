/* Synthetic Home Sharing replies: FPLY headers only plus a zero challenge/body. */
/* Round-1 mode byte (offset 13) is overwritten with the request mode at runtime; */
/* round-2 payload is echoed from the live request. No captured account material. */
static const unsigned char fp_resp1[] = {70,80,76,89,2,1,2,0,0,0,0,130,2,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const unsigned char fp_resp2[] = {70,80,76,89,2,1,4,0,0,0,0,20,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const unsigned char fp_auth[] = {97,101,65,85,0,0,0,44,109,115,116,116,0,0,0,4,0,0,0,200,97,101,65,82,0,0,0,4,0,0,0,3,109,114,99,111,0,0,0,4,0,0,0,0,109,108,99,108,0,0,0,0};
static const unsigned char fp_token[] = {97,101,84,75,0,0,0,24,109,115,116,116,0,0,0,4,0,0,0,200,97,101,84,83,0,0,0,4,0,0,0,0};
