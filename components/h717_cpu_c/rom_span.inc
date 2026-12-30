/* SPDX-License-Identifier: GPL-3.0-only
 * Optional, one sequential compressed run per machine. No decoded pages
 * are prefetched, no extra cache tags are published, and overlays always
 * take priority. The reader is a random-access immutable ROM source. */
enum { SPAN_CAP = 16384 };
static bool span_read(void *ctx, uint32_t offset, uint8_t *dst, size_t length)
{
    H717Machine *m=ctx;
    size_t page=m->span_page;
    bool next=page && m->span_next==page && offset==m->span_end;
    m->span_next=page+1;
    m->span_end=offset+length;
    m->span_used=false;
    if (next && m->span_len && offset>=m->span_start &&
        offset-m->span_start<=m->span_len && length<=m->span_len-(offset-m->span_start)) {
        memcpy(dst,m->span+(offset-m->span_start),length);
        m->span_used=true;
        return true;
    }
    m->span_len=0;
    if (next && !m->span_disabled) {
        size_t total=length;
        for (size_t i=page+1;i<ROM_PAGES && i<=page+15;i++) {
            const uint8_t *entry=m->index+i*12;
            size_t at=read_le32(entry), n=read_le32(entry+4);
            if (at!=offset+total || !n || n>PAGE_SIZE || n>SPAN_CAP-total ||
                at>m->image_size || n>m->image_size-at) break;
            total+=n;
        }
        if (total>length) {
            if (!m->span) {
#ifdef ESP_PLATFORM
                m->span=heap_caps_malloc(SPAN_CAP,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
                m->span=malloc(SPAN_CAP);
#endif
            }
            if (m->span && m->read(m->context,offset,m->span,total)) {
                m->span_len=total;
                m->span_start=offset;
                memcpy(dst,m->span,length);
                m->span_used=true;
                return true;
            }
            /* Short transfers or allocation failure must not stop play. */
            m->span_disabled=true;
        }
    }
    return m->read(m->context,offset,dst,length);
}
