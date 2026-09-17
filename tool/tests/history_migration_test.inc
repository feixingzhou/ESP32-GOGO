
void reset_runtime() {
 next_sequence=oldest_sequence=upload_cursor=0;dropped_records=0;last_record_timestamp=0;
 fake::nvs=fake::committed;fake::fail_write=-1;
}
int main(){
 partition=&fake::partition;history_nvs_handle=1;
 constexpr uint32_t source=0x390000;
 // A full old ring after two complete wraps; first half is acknowledged.
 for(uint32_t gen=256;gen<384;++gen){
  SectorHeader h={};h.magic=kLegacySectorMagic;h.generation=gen;h.crc=crc16(&h,8);
  auto offset=source+(gen%128)*4096;std::memcpy(fake::flash.data()+offset,&h,16);
  for(uint32_t i=0;i<204;++i){
   uint8_t raw[20]={};uint32_t t=1800000000+gen*204+i;
   std::memcpy(raw,&t,4);raw[4]=0xa0;raw[5]=0x0f;raw[8]=75;raw[17]=2;
   auto crc=crc16(raw,18);std::memcpy(raw+18,&crc,2);
   std::memcpy(fake::flash.data()+offset+16+i*20,raw,20);
  }
 }
 auto original=std::vector<uint8_t>(fake::flash.begin()+source,fake::flash.begin()+source+512*1024);
 nvs_set_u32(1,"uplSeq",256*204+13056);nvs_commit(1);
 fake::fail_write=31;assert(migrate_legacy_history()!=ESP_OK);
 assert(std::equal(original.begin(),original.end(),fake::flash.begin()+source));
 reset_runtime();assert(migrate_legacy_history()==ESP_OK);
 assert(next_sequence==26112&&upload_cursor==13056);
 assert(std::equal(original.begin(),original.end(),fake::flash.begin()+source));
 auto end=next_sequence.load();HistoryRecord record={};assert(read_record(end-1,record));
 auto last=record.timestamp;record.timestamp=last;assert(append_record(record)==ESP_OK);
 assert(record.timestamp==last+1);
 reset_runtime();assert(migrate_legacy_history()==ESP_OK);assert(scan_partition()==ESP_OK);
 assert(next_sequence==end+1&&last_record_timestamp==last+1);
 record.timestamp=last;assert(append_record(record)==ESP_OK&&record.timestamp==last+2);
 settings_lock=xSemaphoreCreateMutexStatic(&settings_lock_storage);
 upload_settings.history_upload_enabled=true;
 std::strcpy(upload_settings.influx_url,"http://example.invalid");
 std::strcpy(upload_settings.influx_org,"test");std::strcpy(upload_settings.influx_token,"test-only");
 bms_identities.count=1;bms_identities.identities[0]={2,{6,5,4,3,2,1}};
 upload_cursor=end;fake::http_status=500;
 assert(!upload_batch()&&upload_cursor==end);
 fake::http_status=204;assert(upload_batch()&&upload_cursor==end+2);
 assert(fake::write_url.find("precision=us")!=std::string::npos);
 assert(fake::post_body.find(std::to_string(last+1))!=std::string::npos);
 assert(fake::post_body.find(std::to_string(last+2))!=std::string::npos);
 auto uploaded=upload_cursor.load();auto changed=upload_settings;
 std::strcpy(changed.influx_bucket,"renamed");bms_history_set_settings(changed);assert(upload_cursor==uploaded);
 for(uint32_t i=next_sequence;i<=kRecordCapacity;++i){record.timestamp=last;assert(append_record(record)==ESP_OK);}
 assert(next_sequence==kRecordCapacity+1&&oldest_sequence==kRecordsPerSector);
 assert(read_record(next_sequence-1,record));
 assert(kRecordCapacity==kPartitionBytes/4096*170);
 auto before=next_sequence.load();auto previous_time=record.timestamp;
 fake::torn_write=true;fake::fail_write=fake::writes;
 assert(append_record(record)!=ESP_OK&&next_sequence==before+1);
 fake::fail_write=-1;record.timestamp=previous_time;
 assert(append_record(record)==ESP_OK&&next_sequence==before+2);
 assert(scan_partition()==ESP_OK&&next_sequence==before+2);
 HistoryRecord broken;assert(read_record(before+1,record)&&!read_record(before,broken));
 // An erased gap left by a failed write must not hide a later valid record.
 before=next_sequence;fake::torn_write=false;fake::fail_write=fake::writes;
 assert(append_record(record)!=ESP_OK);fake::fail_write=-1;
 assert(append_record(record)==ESP_OK);assert(scan_partition()==ESP_OK&&next_sequence==before+2);
 while(next_sequence%kRecordsPerSector)assert(append_record(record)==ESP_OK);
 previous_time=record.timestamp;
 assert(prepare_sector(next_sequence/kRecordsPerSector)==ESP_OK);
 assert(scan_partition()==ESP_OK&&last_record_timestamp==previous_time);
 assert(bms_history_init(Settings{})==ESP_OK);
 assert(record_queue->caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
 vQueueDeleteWithCaps(record_queue);
 std::printf("History: %u MiB ring, PSRAM queue, interrupted migration, cursor mapping, unique timestamps, HTTP failure and bucket changes passed\n",kPartitionBytes/1024/1024);
}
