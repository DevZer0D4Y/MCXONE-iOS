/* Exercise the production GetChatUsers and collection methods. Other storage
 * functions are discarded by the linker; no game binaries or UI fixtures run. */
#include <stddef.h>
/* Compatibility declarations for the PC's older Windows SDK. */
float nearbyintf(float);
double nearbyint(double);
int snprintf(char *, size_t, const char *, ...);
/* Keep unrelated registration/storage code local so it can be eliminated. */
static void hle_winrt_storage_init(void);
#include "../runtime/hle_winrt_storage.c"
#include "../runtime/winrt_meta.c"
#include <assert.h>

const WIfaceMeta *winrt_meta_by_iid(const uint8_t *iid)
{
    for (unsigned i = 0; i < winrt_meta_count; ++i)
        if (winrt_meta[i].has_iid && !memcmp(iid, winrt_meta[i].iid, 16))
            return &winrt_meta[i];
    return 0;
}

static uint64_t invoke(uint64_t object, int slot, uint64_t a2, uint64_t a3, uint64_t a4)
{
    Ctx c = {0};
    uint64_t stack[16] = {0};
    c.r[1] = object; c.r[2] = a2; c.r[8] = a3; c.r[9] = a4;
    c.r[4] = (uint64_t)(uintptr_t)stack;
    ((EmptyColl *)(uintptr_t)object)->vtbl[slot](&c);
    assert(c.r[4] == (uint64_t)(uintptr_t)(stack + 1));
    return c.r[0];
}

int main(void)
{
    const WIfaceMeta *iterable = 0;
    for (unsigned i = 0; i < winrt_meta_count; ++i)
        if (!strcmp(winrt_meta[i].name,
            "Windows.Foundation.Collections.IIterable<winrt.Microsoft.Xbox.GameChat.ChatUser>"))
            iterable = &winrt_meta[i];
    assert(iterable);
    assert(!strcmp(chat_cls.name, "Microsoft.Xbox.GameChat.ChatManager"));
    assert(chat_cls.impls[0].fn == Chat_GetChatUsers);
    assert(!strcmp(chat_cls.impls[0].method, "GetChatUsers"));
    for (unsigned trial = 0; trial < 4096; ++trial) {
        Ctx c = {0}; uint64_t stack[16] = {0}, view = 0;
        c.r[4] = (uint64_t)(uintptr_t)stack;
        c.r[2] = (uint64_t)(uintptr_t)&view;
        chat_cls.impls[0].fn(&c);
        assert(!c.r[0] && view);
        uint32_t size = 0xcccccccc;
        assert(!invoke(view,7,(uint64_t)(uintptr_t)&size,0,0) && !size);
        uint64_t item = 0xccccccccccccccccULL;
        assert(invoke(view,6,0,(uint64_t)(uintptr_t)&item,0)==0x8000000bu && !item);
        uint32_t index = 99; unsigned char found = 99;
        assert(!invoke(view,8,0,(uint64_t)(uintptr_t)&index,(uint64_t)(uintptr_t)&found));
        assert(!index && !found);
        uint64_t items[2] = {77,88}; uint32_t actual = 99;
        Ctx many = {0}; uint64_t many_stack[16] = {0};
        many.r[1] = view; many.r[2] = 0; many.r[8] = 2;
        many.r[9] = (uint64_t)(uintptr_t)items;
        many.r[4] = (uint64_t)(uintptr_t)many_stack;
        many_stack[5] = (uint64_t)(uintptr_t)&actual;
        ((EmptyColl *)(uintptr_t)view)->vtbl[9](&many);
        assert(!many.r[0] && !actual && items[0] == 77 && items[1] == 88);
        assert(many.r[4] == (uint64_t)(uintptr_t)(many_stack + 1));
        uint64_t able = 0, iterator = 0;
        assert(!invoke(view,0,(uint64_t)(uintptr_t)iterable->iid,(uint64_t)(uintptr_t)&able,0));
        assert(able && able != view);
        assert(!invoke(able,6,(uint64_t)(uintptr_t)&iterator,0,0) && iterator);
        unsigned char current = 99;
        assert(!invoke(iterator,7,(uint64_t)(uintptr_t)&current,0,0) && !current);
        current = 99;
        assert(!invoke(iterator,8,(uint64_t)(uintptr_t)&current,0,0) && !current);
        actual = 99;
        assert(!invoke(iterator,9,2,(uint64_t)(uintptr_t)items,(uint64_t)(uintptr_t)&actual));
        assert(!actual && items[0] == 77 && items[1] == 88);
        item = 99;
        assert(invoke(iterator,6,(uint64_t)(uintptr_t)&item,0,0)==0x8000000bu && !item);
        assert(!invoke(iterator,2,0,0,0));
        assert(!invoke(able,2,0,0,0));
        assert(invoke(view,1,0,0,0)==2);
        assert(invoke(view,2,0,0,0)==1);
        assert(!invoke(view,2,0,0,0));
    }
    puts("4096 production chat-user collection/iterator lifecycles passed");
    return 0;
}
