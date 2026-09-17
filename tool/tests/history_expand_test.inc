int main() {
    partition=&fake::partition; history_nvs_handle=1;
    constexpr uint32_t source=0x290000, old_capacity=512*170, first=128*170;
    for(uint32_t gen=1024;gen<1536;++gen) {
        SectorHeader header={};header.magic=kSectorMagic;header.generation=gen;
        header.crc=crc16(&header,offsetof(SectorHeader,crc));
        auto offset=source+(gen%512)*4096;
        std::memcpy(fake::flash.data()+offset,&header,sizeof(header));
        for(uint32_t index=0;index<170;++index) {
            HistoryRecord record={};record.timestamp=1800000000000000ULL+gen*170+index;
            record.voltage_centi_v=5200;record.soc=70;record.flags=index%2+2;
            record.crc=crc16(&record,offsetof(HistoryRecord,crc));
            std::memcpy(fake::flash.data()+offset+16+index*24,&record,24);
        }
    }
    const auto original=std::vector<uint8_t>(fake::flash.begin()+source,fake::flash.begin()+source+0x200000);
    const uint32_t old_cursor=1024*170+old_capacity/2;
    nvs_set_u8(1,"fmtVer",2);nvs_set_u32(1,"uplSeq2",old_cursor);nvs_commit(1);
    fake::fail_write=31;fake::torn_write=true;
    assert(migrate_legacy_history()!=ESP_OK);
    assert(std::equal(original.begin(),original.end(),fake::flash.begin()+source));
    fake::nvs=fake::committed;fake::fail_write=-1;fake::fail_nvs_key="fmtAddr";
    assert(migrate_legacy_history()!=ESP_OK); // Converted cursor commits, layout marker fails.
    uint32_t cursor;assert(nvs_get_u32(1,"uplSeq2",&cursor)==ESP_OK&&cursor==old_cursor);
    fake::nvs=fake::committed;fake::fail_nvs_key.clear();
    assert(migrate_legacy_history()==ESP_OK&&scan_partition()==ESP_OK);
    assert(oldest_sequence==first&&next_sequence==first+old_capacity);
    assert(upload_cursor==first+old_capacity/2);
    assert(std::equal(original.begin(),original.end(),fake::flash.begin()+source));
    HistoryRecord last={};assert(read_record(next_sequence-1,last));
    assert(last.timestamp==1800000000000000ULL+1536*170-1);
    assert(last.flags==3);
    const int writes=fake::writes;
    assert(migrate_legacy_history()==ESP_OK&&fake::writes==writes); // No replay on reboot.
    for(int i=0;i<171;++i)assert(append_record(last)==ESP_OK);
    assert(oldest_sequence==first); // Appending must not expose unused prefix slots.
    assert(kRecordCapacity==261120);
    std::puts("History expansion: 2 to 6 MiB, wrapped source, torn write, marker failure, cursor and timestamp preservation passed");
}
