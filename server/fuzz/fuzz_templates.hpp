// The session fuzzer's requests; a test holds the measure.set ones against the server's parser.
#pragma once

#include <array>

namespace rfbench_fuzz {

struct Template {
  char const *method;
  char const *params;
};

// "$x", "$y": two channels of the stream; "$op": a running operation; "$other": another open device.
inline std::array const templates{
    Template{
        .method = "measure.set",
        .params =
            R"({"traces":[{"id":1,"mode":"average","count":3},{"id":2,"source":"$x","mode":"max_hold","math":"/T2M3","offset":-3},{"id":12,"mode":"min_hold","math":"-T1","smoothing":5}]})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"markers":[{"id":"M1","kind":"peak"},{"id":"M2","kind":"next_peak","of":"M1"},{"id":"M3","kind":"x","x":1e8,"reference":"M1"},{"id":"M4","kind":"ndb","of":"M1","db":3},{"id":"M5","kind":"noise","x":1e8,"channel":"$y"},{"id":"M6","kind":"min","memory":1}]})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"limits":[{"id":"L1","kind":"upper","unit":"dBm","points":[{"x":0,"y":-50},{"x":6e9,"y":-20}]},{"id":"L2","kind":"lower","unit":"dB","relative":true,"reference":"M1","points":[{"x":0,"y":-50},{"x":6e9,"y":-20}]}],"markers":[{"id":"M1","kind":"peak"}],"stop_on_fail":true})"},
    Template{.method = "measure.set", .params = R"({"ripple":[{"id":"R1","trace_no":1,"format":"logmag","bands":[{"f1":1e6,"f2":5e9,"max":1}]}]})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"time_domain":{"mode":"bandpass","window":"kaiser","points":101,"gate":{"on":true,"start":0,"stop":1e-8,"shape":"normal"}},"delay_aperture":3})"},
    Template{.method = "measure.set", .params = R"({"time_domain":{"mode":"lowpass_step","start":0,"stop":1e-8,"points":51,"velocity_factor":0.7}})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"port_extension":{"on":true,"ports":[{"delay":1e-9,"loss":0.1,"loss_hz":1e9},{"delay":0}]},"fixtures":[{"name":"f","port":1,"points":[[0,0,0,1,0,1,0,0,0],[9e9,0,0,0,1,0,1,0,0]]}]})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"transducers":[{"name":"cable","kind":"loss","points":[[1,0],[6e9,5]]},{"name":"ant","kind":"antenna","points":[[1,10],[6e9,30]]}]})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"channel_power","fields":{"start":9e7,"stop":1.1e8}}})"},
    Template{.method = "measure.set",
             .params = R"({"measurement":{"id":"aclr","fields":{"start":9.9e7,"stop":1.01e8,"adjacent":[{"offset":2e6,"bandwidth":1e6}]}}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"obw","fields":{"mode":"db_down","db_down":3}}})"},
    Template{.method = "measure.set",
             .params = R"({"measurement":{"id":"cnr","fields":{"start":9.9e7,"stop":1.01e8,"noise_offset":3e6,"noise_bandwidth":1e6}}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"harmonics","fields":{"count":3,"window":1e6}}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"toi","fields":{"window":1e5}}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"peak_table","fields":{"peaks":10,"threshold":-80}}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"burst","fields":{"db":3}}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"gate","fields":{"gate_start":0,"gate_stop":1}}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"am"}})"},
    Template{.method = "measure.set", .params = R"({"measurement":{"id":"cable_loss","fields":{"start":1e6,"stop":1e9,"length":2}}})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"measurement":{"id":"phase_noise","fields":{"offsets":[{"offset":1e3,"limit":-80},{"offset":1e4}],"sides":"better","int_start":1e3,"int_stop":1e6}}})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"measurement":{"id":"sem","fields":{"start":9.9e7,"stop":1.01e8,"segments":[{"start":1e6,"stop":2e6,"from":"carrier","side":"both","level":-30,"unit":"dBc","bandwidth":1e5}]}}})"},
    Template{
        .method = "measure.set",
        .params =
            R"({"measurement":{"id":"spurious","fields":{"ranges":[{"start":9e7,"stop":1.1e8,"from":"zero","side":"both","level":-60,"unit":"abs"}],"exclude":1e6}}})"},
    Template{.method = "measure.set", .params = R"({"spectrum":{"rbw":1000,"window":"hann","detector":"peak"}})"},
    Template{.method = "measure.set", .params = R"({"iq_view":{"demod":"fm","span":0.001,"bandwidth":1e5,"low_pass":1e4,"deemphasis":5e-5}})"},
    Template{.method = "measure.set", .params = R"({})"},
    Template{.method = "measure.reset", .params = R"({})"},
    Template{.method = "measure.store", .params = R"({"trace":1})"},
    Template{.method = "measure.store", .params = R"({"trace":2,"memory":3})"},
    Template{.method = "measure.clear", .params = R"({"trace":1})"},
    Template{.method = "measure.save", .params = R"({"trace":1})"},
    Template{.method = "measure.load", .params = R"({"trace":2,"file":"$file"})"},
    Template{.method = "measure.limit.export", .params = R"({"id":"L1","format":"csv"})"},
    Template{.method = "measure.limit.import", .params = R"({"file":"$file"})"},
    Template{.method = "measure.ripple.export", .params = R"({"id":"R1"})"},
    Template{.method = "measure.ripple.import", .params = R"({"file":"$file"})"},
    Template{.method = "measure.transducer.export", .params = R"({"name":"cable","format":"csv"})"},
    Template{.method = "measure.transducer.import", .params = R"({"file":"$file"})"},
    Template{.method = "measure.fixture.import", .params = R"({"port":1,"name":"f","file":"$file"})"},
    Template{.method = "measure.extension.auto", .params = R"({"port":1})"},
    Template{.method = "record.start", .params = R"({"seconds":0.02})"},
    Template{.method = "record.start", .params = R"({"bytes":65536})"},
    Template{.method = "record.stop", .params = R"({})"},
    Template{.method = "recordings.list", .params = R"({})"},
    Template{.method = "recordings.delete", .params = R"({"name":"$recording"})"},
    Template{.method = "calibration.detect", .params = R"({"ecal":"$other"})"},
    Template{.method = "calibration.run", .params = R"({"ecal":"$other","ports":{"1":"auto","2":"auto"}})"},
    Template{.method = "calibration.clear", .params = R"({})"},
    Template{.method = "calibration.save", .params = R"({})"},
    Template{.method = "calibration.load", .params = R"({})"},
    Template{.method = "calibration.load", .params = R"({"file":"$file","force":true})"},
    Template{.method = "calibration.manual.start", .params = R"({"ports":[1]})"},
    Template{.method = "calibration.manual.start", .params = R"({"ports":[1,2]})"},
    Template{.method = "calibration.manual.measure", .params = R"({"step":"open:1"})"},
    Template{.method = "calibration.manual.measure", .params = R"({"step":"short:1"})"},
    Template{.method = "calibration.manual.measure", .params = R"({"step":"load:1"})"},
    Template{.method = "calibration.manual.solve", .params = R"({})"},
    Template{.method = "calibration.manual.abandon", .params = R"({})"},
    Template{
        .method = "calibration.level.run",
        .params =
            R"({"name":"a","generator":"$other","loss_db":20,"start_hz":1e8,"stop_hz":2e8,"points":2,"max_points":2,"gain_points":0,"settle_ms":1})"},
    Template{
        .method = "calibration.level.run",
        .params =
            R"({"name":"b","generator":"manual","loss_db":20,"start_hz":1e8,"stop_hz":2e8,"points":2,"max_points":2,"gain_points":0,"settle_ms":1})"},
    Template{.method = "calibration.level.continue", .params = R"({"operation":"$op"})"},
    Template{.method = "calibration.level.list", .params = R"({})"},
    Template{.method = "calibration.level.load", .params = R"({"name":"a"})"},
    Template{.method = "calibration.level.clear", .params = R"({})"},
    Template{.method = "calibration.level.rename", .params = R"({"name":"a","to":"b"})"},
    Template{.method = "calibration.level.delete", .params = R"({"name":"b"})"},
    Template{.method = "calibration.level.export", .params = R"({"name":"a"})"},
    Template{.method = "calibration.level.import", .params = R"({"name":"a","file":"$file"})"},
    Template{.method = "calibration.level.import", .params = R"({"name":"a","file":{"base64":"MWU4LC01MAoyZTgsLTUxCg=="}})"},
    Template{.method = "calibration.kit.list", .params = R"({})"},
    Template{.method = "calibration.kit.save", .params = R"({"kit":{"name":"k"}})"},
    Template{.method = "calibration.kit.delete", .params = R"({"name":"k"})"},
    Template{.method = "run.start",
             .params = R"({"profile":{"id":"p","limits":[{"start":-2e6,"stop":2e6,"level":-60,"unit":"dBm","from":"zero"}],)"
                       R"("steps":[{"id":"a","action":"sweep","start":9e7,"stop":1.1e8,"conditions":{"rbw":1e5}},{"id":"b","action":"remeasure"}]},)"
                       R"("inputs":{}})"},
    Template{.method = "run.estimate",
             .params =
                 R"({"profile":{"id":"p","steps":[{"id":"a","action":"sweep","start":9e7,"stop":1.1e8,"conditions":{"rbw":1e5}}]},"inputs":{}})"},
    Template{.method = "run.profiles", .params = R"({})"},
    Template{.method = "measure.methods", .params = R"({})"},
    Template{.method = "device.autoset", .params = R"({})"},
    Template{.method = "device.preset", .params = R"({})"},
    Template{.method = "response.run",
             .params = R"({"generator":"$other","sweep":"frequency","start":9e7,"stop":1.1e8,"points":3,"level_dbm":-30,"settle_ms":1})"},
    Template{.method = "run.continue", .params = R"({"steps":["a"]})"},
    Template{.method = "run.stop", .params = R"({})"},
    Template{.method = "run.clear", .params = R"({})"},
    Template{.method = "monitor.start", .params = R"({"threshold":-60,"hold_s":0})"},
    Template{.method = "monitor.stop", .params = R"({})"},
    Template{.method = "monitor.clear", .params = R"({})"},
    Template{.method = "monitor.events", .params = R"({})"},
    Template{.method = "monitor.logs", .params = R"({})"},
    Template{.method = "monitor.delete", .params = R"({"name":"a"})"},
};

} // namespace rfbench_fuzz
