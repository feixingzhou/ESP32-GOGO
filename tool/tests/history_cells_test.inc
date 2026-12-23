constexpr uint64_t epoch=1800000000000000ULL;
const uint8_t peer_a[6]={6,5,4,3,2,1},peer_b[6]={12,11,10,9,8,7};

void reset_history() {
    if(record_queue)vQueueDeleteWithCaps(record_queue);
    record_queue=xQueueCreateWithCaps(64,sizeof(PendingRecord),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    partition=&fake::partition;history_nvs_handle=1;
    std::fill(fake::flash.begin(),fake::flash.end(),0xff);
    fake::nvs.clear();fake::committed.clear();fake::posts.clear();fake::post_body.clear();
    fake::writes=0;fake::fail_write=-1;fake::fail_read_offset=-1;fake::torn_write=false;fake::fail_psram_alloc=false;
    fake::http_status=204;fake::now=1000;
    next_sequence=oldest_sequence=upload_cursor=dropped_records=inflight_records=0;
    last_record_timestamp=0;bms_identities={};
    std::fill(std::begin(last_cell_record_us),std::end(last_cell_record_us),0);
    std::fill(std::begin(have_cell_record),std::end(have_cell_record),false);
    settings_lock=xSemaphoreCreateMutexStatic(&settings_lock_storage);
    upload_settings={};upload_settings.history_upload_enabled=true;
    std::strcpy(upload_settings.influx_url,"http://example.invalid");
    std::strcpy(upload_settings.influx_org,"test");std::strcpy(upload_settings.influx_bucket,"test");
    std::strcpy(upload_settings.influx_token,"test-only");
}
BmsData data_for(uint16_t count=16) {
    BmsData d;d.valid=true;d.cell_count=count;d.total_voltage=52.8f;d.power=123;d.soc=80;
    for(unsigned i=0;i<std::min<size_t>(count,APP_MAX_CELLS);++i)d.cell_voltage[i]=3.3f+i/1000.0f;
    return d;
}
void queue_sample(unsigned ms,const uint8_t* peer=peer_a,uint16_t count=16,uint64_t timestamp=0) {
    fake::now=500000+ms;auto d=data_for(count); // Parsing may occur long after radio receipt.
    assert(bms_history_record(d,peer,timestamp?timestamp:epoch+static_cast<uint64_t>(ms)*1000,
                             static_cast<uint64_t>(1000+ms)*1000));
}
void drain() {
    PendingRecord p;
    while(xQueueReceive(record_queue,&p,0)==pdTRUE){assert(append_pending_record(p)==ESP_OK);--inflight_records;}
}
void upload_all() {
    while(upload_cursor<next_sequence){const auto before=upload_cursor.load();assert(upload_batch());assert(upload_cursor>before);}
}
size_t occurrences(const std::string& s,const std::string& needle) {
    size_t n=0,pos=0;while((pos=s.find(needle,pos))!=std::string::npos){++n;pos+=needle.size();}return n;
}
std::string uploaded_text(){std::string s;for(auto& body:fake::posts)s+=body;return s;}

int main() {
    reset_history();
    for(unsigned second=0;second<10;++second)queue_sample(second*1000);
    fake::now=900000;drain(); // Slow worker must use receive time, not drain time.
    assert(next_sequence==18); // Ten core records plus four two-slot voltage groups.
    unsigned core_count=0,cell_count=0;
    for(uint32_t seq=0;seq<next_sequence;){
        HistoryRecord core;CellRecordHead head;uint16_t mv[APP_MAX_CELLS]={};
        if(read_record(seq,core)){++core_count;++seq;}
        else {assert(read_cell_record(seq,head,mv));assert(head.count==16&&mv[15]==3315);
            assert(head.timestamp==epoch+cell_count*3000000ULL);++cell_count;seq+=cell_record_slots(head.count);}
    }
    assert(core_count==10&&cell_count==4);
    auto end=next_sequence.load();
    fake::fail_read_offset=record_offset(2);assert(!upload_batch()&&upload_cursor==0&&fake::posts.empty());
    fake::fail_read_offset=-1;fake::http_status=500;assert(!upload_batch()&&upload_cursor==0);
    fake::posts.clear();fake::http_status=204;upload_all();auto text=uploaded_text();
    assert(upload_cursor==end&&occurrences(text,"gogo_bms,device=")==10);
    assert(occurrences(text,"gogo_bms_cells,device=")==4&&text.find("cell_16_v=3.315")!=std::string::npos);
    assert(text.find("cell_17_v=")==std::string::npos);
    const auto saved_cursor=upload_cursor.load();auto changed=upload_settings;
    std::strcpy(changed.influx_bucket,"renamed");bms_history_set_settings(changed);assert(upload_cursor==saved_cursor);
    queue_sample(10000,peer_b);drain();assert(next_sequence==end+3); // Separate BMS cadence.
    end=next_sequence;queue_sample(10000,peer_a);drain();assert(next_sequence==end+1);
    queue_sample(12000,peer_a,16,epoch-1000000);drain();assert(next_sequence==end+4); // Wall-clock rollback.
    queue_sample(14999,peer_a,16,epoch+9000000000ULL);drain();assert(next_sequence==end+5); // Wall-clock jump.
    queue_sample(15000,peer_a);drain();assert(next_sequence==end+8);

    reset_history();auto d=data_for();d.cell_voltage[0]=0;d.cell_voltage[1]=NAN;
    assert(bms_history_record(d,peer_a,epoch,1000000));drain();upload_all();text=uploaded_text();
    assert(text.find("cell_01_v=0.000")!=std::string::npos&&text.find("cell_02_v=")==std::string::npos);
    assert(text.find("cell_03_v=3.302")!=std::string::npos); // Physical indices never shift.

    // Upgrade a partially used GOG2 sector in place, retaining its acknowledged cursor.
    reset_history();const auto slot=bms_slot_for_peer(peer_a);assert(slot==2);
    SectorHeader old={};old.magic=kSectorMagic;old.generation=0;old.crc=crc16(&old,8);
    std::memcpy(fake::flash.data()+partition->address,&old,sizeof(old));
    HistoryRecord core={};core.timestamp=epoch;core.soc=70;core.flags=slot;core.crc=crc16(&core,22);
    std::memcpy(fake::flash.data()+partition->address+16,&core,24);
    ++core.timestamp;core.crc=crc16(&core,22);std::memcpy(fake::flash.data()+partition->address+40,&core,24);
    const auto original=std::vector<uint8_t>(fake::flash.begin()+partition->address,fake::flash.begin()+partition->address+4096);
    nvs_set_u8(1,"fmtVer",2);nvs_set_u32(1,"fmtAddr",partition->address);
    nvs_set_u32(1,kUploadCursorKey,1);nvs_commit(1);
    vQueueDeleteWithCaps(record_queue);record_queue=nullptr;auto settings=upload_settings;
    assert(bms_history_init(settings)==ESP_OK&&next_sequence==2&&upload_cursor==1);
    const int notifications_before = fake::notifications;
    queue_sample(3000);
    assert(fake::notifications == notifications_before + 1);
    bms_history_begin_upload_window();
    assert(fake::notifications == notifications_before + 2);
    bms_history_end_upload_window();
    drain();assert(next_sequence==173&&upload_cursor==1);
    assert(std::equal(original.begin(),original.end(),fake::flash.begin()+partition->address));
    upload_all();text=uploaded_text();assert(occurrences(text,"gogo_bms,device=")==2);
    assert(occurrences(text,"gogo_bms_cells,device=")==1&&dropped_records==0);
    assert(scan_partition()==ESP_OK&&next_sequence==173&&last_record_timestamp==epoch+3000000);

    // Torn tails/commit heads never produce a partial voltage group, and reboot can append safely.
    for(int fail=0;fail<2;++fail){
        reset_history();queue_sample(0);PendingRecord pending;assert(xQueueReceive(record_queue,&pending,0));--inflight_records;
        pending.record.flags=bms_slot_for_peer(peer_a);assert(append_record(pending.record)==ESP_OK);
        const auto start=next_sequence.load();fake::torn_write=true;fake::fail_write=fake::writes+fail;
        assert(append_cell_record(pending)!=ESP_OK);fake::fail_write=-1;
        assert(scan_partition()==ESP_OK);CellRecordHead head;uint16_t mv[APP_MAX_CELLS];assert(!read_cell_record(start,head,mv));
        queue_sample(3000);drain();upload_all();text=uploaded_text();
        assert(occurrences(text,"gogo_bms_cells,device=")==1&&occurrences(text,"gogo_bms,device=")==2);
    }

    // Reserve a complete group at the sector edge; padding is not a corrupt sample.
    reset_history();core={};core.timestamp=epoch;core.flags=bms_slot_for_peer(peer_a);core.soc=70;
    for(int i=0;i<168;++i)assert(append_record(core)==ESP_OK);
    queue_sample(3000);drain();assert(next_sequence==172);
    CellRecordHead head;uint16_t mv[APP_MAX_CELLS];assert(read_cell_record(170,head,mv));
    upload_all();assert(dropped_records==0);

    // Large and fallback upload bodies must make progress without acknowledging unsent points.
    for(bool fallback:{false,true}){
        reset_history();fake::fail_psram_alloc=fallback;
        for(unsigned i=0;i<600;++i){queue_sample(i*3000,peer_a,32);drain();}
        fake::http_status=500;assert(!upload_batch()&&upload_cursor==0);
        fake::posts.clear();fake::http_status=204;upload_all();text=uploaded_text();
        assert(occurrences(text,"gogo_bms_cells,device=")==600&&occurrences(text,"gogo_bms,device=")==600);
        for(const auto& body:fake::posts)assert(body.size()<(fallback?kFallbackUploadBodyBytes:kUploadBodyBytes));
        assert(text.find("cell_32_v=3.331")!=std::string::npos&&dropped_records==0);
    }
    // Actual mixed ring rotation at one core frame/s and one 16-cell group/3 s.
    reset_history();unsigned seconds=0;
    while(oldest_sequence==0){queue_sample(seconds++*1000);drain();}
    assert(next_sequence>kRecordCapacity&&oldest_sequence==kRecordsPerSector);
    assert(scan_partition()==ESP_OK);assert(read_record(next_sequence-1,core)||read_cell_record(next_sequence-2,head,mv));
    std::printf("History cells: 3-second cadence, independent peers, rollback, legacy cursor, torn groups, boundaries, upload budgets passed; ring wraps after %.2f hours\n",seconds/3600.0);
    vQueueDeleteWithCaps(record_queue);record_queue=nullptr;
}
