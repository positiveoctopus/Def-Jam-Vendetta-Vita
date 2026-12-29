/* djv_mtap.c - the multitap driver (MTAPMAN.IRX, RPC servers 0x80000901-0x80000905): no multitap is connected. */
#include "hle.h"

#define DJV_MTAP_VERSION 0x0205

static int ret(uint32_t recv, uint32_t rsize, uint32_t off, uint32_t v)
{
    if (recv && rsize >= off + 4) sw_(recv + off, v);
    return 0;
}
static int port_open(R5900Ctx *c, uint32_t f, uint32_t m, uint32_t s, uint32_t sn, uint32_t r, uint32_t rn)
{ (void)c; (void)f; (void)m; (void)s; (void)sn; return ret(r, rn, 4, 1); }
static int connection(R5900Ctx *c, uint32_t f, uint32_t m, uint32_t s, uint32_t sn, uint32_t r, uint32_t rn)
{ (void)c; (void)f; (void)m; (void)s; (void)sn; return ret(r, rn, 4, 0); }
static int slot(R5900Ctx *c, uint32_t f, uint32_t m, uint32_t s, uint32_t sn, uint32_t r, uint32_t rn)
{ (void)c; (void)f; (void)m; (void)s; (void)sn; return ret(r, rn, 8, 0); }
static int version(R5900Ctx *c, uint32_t f, uint32_t m, uint32_t s, uint32_t sn, uint32_t r, uint32_t rn)
{ (void)c; (void)f; (void)m; (void)s; (void)sn; return ret(r, rn, 0, DJV_MTAP_VERSION); }

void djv_mtap_init(void)
{
    hle_rpc_register(0x80000901, port_open);
    hle_rpc_register(0x80000902, port_open);
    hle_rpc_register(0x80000903, connection);
    hle_rpc_register(0x80000904, slot);
    hle_rpc_register(0x80000905, version);
}
