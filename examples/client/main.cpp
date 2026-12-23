#include <cmath>
#include <cxx11_compat.hpp>
#include <version.hpp>

#include <external_warnings.hpp>
EXTERNAL_WARNINGS_PUSH
#include <args.hxx>
EXTERNAL_WARNINGS_POP

#include <format/ctrl/cid.hpp>
#include <format/ctrl/identity.hpp>

#include <loglet/loglet.hpp>
#include <lpp/assistance_data.hpp>
#include <lpp/messages/provide_location_information.hpp>
#include <lpp/provide_capabilities.hpp>
#include <scheduler/timeout.hpp>
#include <supl/jer.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>

#ifdef DATA_TRACING
#include <datatrace/datatrace.hpp>
#endif

#include <client-io/io.hpp>
#include <client-io/registry.hpp>
#include <client-io/tbin_input.hpp>
#include "processor/control.hpp"
#include "processor/interface_stages.hpp"
#include "processor/location_information.hpp"
#include "processor/lpp.hpp"
#include "processor/lpp_static_repeat.hpp"
#include "processor/message_stats.hpp"
#include "processor/nmea.hpp"
#include "processor/ntrip_source.hpp"
#include "processor/raw.hpp"
#include "processor/rtcm.hpp"
#include "processor/test.hpp"
#include "processor/ubx.hpp"
#include "processor/ubx_options.hpp"

#if defined(INCLUDE_GENERATOR_RTCM)
#include "processor/lpp2eph.hpp"
#include "processor/lpp2frame_rtcm.hpp"
#include "processor/lpp2rtcm.hpp"
#include "processor/rtcm2eph.hpp"
#include "processor/ubx2eph.hpp"
#endif

#if defined(INCLUDE_GENERATOR_SPARTN)
#include "processor/lpp2spartn.hpp"
#endif

#if defined(INCLUDE_GENERATOR_TOKORO)
#include "processor/agnss.hpp"
#include "processor/tokoro.hpp"
#endif

#ifdef DATA_TRACING
#include "processor/possib_logger.hpp"
#endif

#include "client.hpp"
#include "io.hpp"
#include "raw_message.hpp"
#include "tag_registry.hpp"

LOGLET_MODULE(client);
LOGLET_MODULE(output);
LOGLET_MODULE(p);
#undef LOGLET_CURRENT_MODULE
#define LOGLET_CURRENT_MODULE &LOGLET_MODULE_REF(client)

static void client_request(Program& program, lpp::Client& client) {
    if (!program.config.assistance_data.enabled) {
        DEBUGF("assistance data is disabled");
        return;
    } else if (!program.cell) {
        ERRORF("internal error: no cell information");
        return;
    }

    auto cell = *program.cell.get();
    if (program.assistance_data_request_count == 0 && program.initial_cell &&
        !program.config.assistance_data.use_latest_cell_on_reconnect) {
        cell = *program.initial_cell;
        DEBUGF("using initial cell for first assistance data request");

        // To ensure that a cell change event is triggered after the first
        // assistance data request, we need to invalidate the current cell
        // information by resetting the cell to the initial cell.
        program.cell.reset(new supl::Cell(cell));
    }

    DEBUGF("request assistance data (GNSS)");

    program.assistance_data_request_count++;
    program.assistance_data_session = client.request_assistance_data({
        program.config.assistance_data.type,
        cell,
        {
            program.config.assistance_data.gps,
            program.config.assistance_data.glonass,
            program.config.assistance_data.galileo,
            program.config.assistance_data.beidou,
        },
        {
            program.config.assistance_data.delivery_amount,
            program.config.assistance_data.antenna_height,
            program.config.assistance_data.disable_update_capabilities,
            program.config.assistance_data.rtk_observations,
            program.config.assistance_data.rtk_residuals,
            program.config.assistance_data.rtk_bias_information,
            program.config.assistance_data.ssr_clock,
            program.config.assistance_data.ssr_orbit,
            program.config.assistance_data.ssr_code_bias,
            program.config.assistance_data.ssr_phase_bias,
            program.config.assistance_data.ssr_stec,
            program.config.assistance_data.ssr_gridded,
            program.config.assistance_data.ssr_ura,
            program.config.assistance_data.ad_ref_location,
            program.config.assistance_data.ad_rti,
            program.config.assistance_data.ad_almanac,
            program.config.assistance_data.ad_aux_info,
        },
        [&program](lpp::Client&, lpp::Message message) {
            INFOF("provide assistance data (non-periodic)");
            program.stream.push(std::move(message), program.lpp_tag);
        },
        [&program](lpp::Client&, lpp::PeriodicSessionHandle, lpp::Message message) {
            INFOF("provide assistance data (periodic)");
            program.stream.push(std::move(message), program.lpp_tag);
        },
        [](lpp::Client&, lpp::PeriodicSessionHandle) {
            INFOF("request assistance data (started)");
        },
        [](lpp::Client&, lpp::PeriodicSessionHandle) {
            INFOF("request assistance data (ended)");
        },
        [&](lpp::Client&) {
            ERRORF("request assistance data failed");
        },
    });
}

static void client_request_assisted_gnss(Program& program, lpp::Client& client) {
    if (!program.cell) {
        ERRORF("internal error: no cell information");
        return;
    }

    DEBUGF("request assistance data (AGNSS)");

    auto cell = *program.cell.get();
    client.request_assistance_data({
        lpp::SingleRequestAssistanceData::Type::AGNSS,
        cell,
        {
            program.config.assistance_data.gps,
            program.config.assistance_data.glonass,
            program.config.assistance_data.galileo,
            program.config.assistance_data.beidou,
        },
        {
            program.config.assistance_data.ad_ref_location,
            program.config.assistance_data.ad_rti,
            program.config.assistance_data.ad_almanac,
            program.config.assistance_data.ad_aux_info,
        },
        [&program](lpp::Client&, lpp::Message message) {
            INFOF("[AGNSS] provide assistance data");
            program.stream.push(std::move(message), program.lpp_tag);
        },
        [&](lpp::Client&) {
            ERRORF("[AGNSS] request assistance data failed");
        },
    });
}

static void client_location_information(Program& program, lpp::Client& client) {
    if (!program.config.location_information.unsolicited) {
        return;
    } else if (!program.config.location_information.enable) {
        DEBUGF("location information is disabled");
        return;
    }

    lpp::PeriodicLocationInformationDeliveryDescription description{};
    description.ha_gnss_metrics            = true;
    description.reporting_amount_unlimited = true;
    description.reporting_interval         = std::chrono::seconds(1);
    description.coordinate_type.ha_ellipsoid_point_with_altitude_and_uncertainty_ellipsoid = true;
    description.coordinate_type.ha_ellipsoid_point_with_scalable_altitude_and_uncertainty_ellipse =
        true;
    description.coordinate_type.ha_ellipsoid_point_with_scalable_uncertainty_ellipse = true;
    description.coordinate_type.ha_ellipsoid_point_with_uncertainty_ellipse          = true;

    client.start_periodic_location_information(description);
    DEBUGF("started periodic location information");
}

static void client_initialize(Program& program, lpp::Client&) {
    program.lpp_clients[0]->on_connected = [](lpp::Client&) {
        INFOF("connected to location server");
    };

    program.lpp_clients[0]->on_disconnected = [&program](lpp::Client&) {
        INFOF("disconnected from location server");
        program.is_disconnected               = true;
        program.assistance_data_request_count = 0;

        if (program.config.location_server.shutdown_on_disconnect) {
            INFOF("shutting down location server");
            exit(1);
        }
    };

    program.lpp_clients[0]->on_lpp_payload = [&program](lpp::Client&, uint8_t const* data,
                                                        size_t size, bool) {
        program.stream.push(LppRawPayload{data, size}, program.lpp_tag);
    };

    auto supl_jer_output = false;
    for (auto const& output : program.output.outputs) {
        if (output.supl_jer_support()) supl_jer_output = true;
    }
    if (supl_jer_output && lpp::Session::jer_supported()) {
        program.lpp_clients[0]->on_supl_pdu = [&program](lpp::Client&, bool sent,
                                                         ULP_PDU const& pdu) {
            auto json = supl::encode_ulp_pdu_jer(pdu);
            if (json.empty()) {
                DEBUGF("supl-jer: failed to encode ULP PDU");
                return;
            }
            std::string line =
                sent ? "{\"direction\":\"sent\",\"pdu\":" : "{\"direction\":\"received\",\"pdu\":";
            line += json;
            line += "}\n";
            program.stream.push(SuplJerMessage{std::move(line)}, program.lpp_tag);
        };
    }

    program.lpp_clients[0]->on_provide_capabilities = [&program](lpp::Client& client) {
        INFOF("capabilities handshake completed");
        client_request(program, client);
        client_location_information(program, client);
    };

    program.lpp_clients[0]->on_request_location_information = [&program](
                                                                  lpp::Client&,
                                                                  lpp::TransactionHandle const&,
                                                                  lpp::Message const&) {
        INFOF("request location information");

        if (program.config.location_information.unsolicited) {
            WARNF("unsolicited location information already requested");
            WARNF("the request location information will be ignored");
            return true;
        }

        if (!program.config.location_information.enable) {
            WARNF("ignoring request location information because location information is disabled");
            return true;
        }

        return false;
    };

    program.lpp_clients[0]->on_provide_location_information =
        [&program](lpp::Client&, lpp::LocationInformationDelivery const&,
                   lpp::messages::ProvideLocationInformation& data) {
            INFOF("provide location information");

            if (program.latest_location_information.has_value()) {
                if (program.latest_location_information_submitted) {
                    WARNF("location information already submitted, cannot provide again");
                    return false;
                }

                data.location_information = program.latest_location_information.const_value();
                data.gnss_metrics         = program.latest_gnss_metrics;
                program.latest_location_information_submitted = true;
                return true;
            }

            WARNF("no location information available from GNSS receiver");
            return false;
        };

    if (program.config.assistance_data.request_assisted_gnss) {
        client_request_assisted_gnss(program, *program.lpp_clients[0]);
    }

    // Configure Capaiblities
    lpp::ProvideCapabilities capabilities{};
    capabilities.gnss.gps =
        program.config.assistance_data.gps && !program.config.assistance_data.no_support_gps;
    capabilities.gnss.glonass = program.config.assistance_data.glonass &&
                                !program.config.assistance_data.no_support_glonass;
    capabilities.gnss.galileo = program.config.assistance_data.galileo &&
                                !program.config.assistance_data.no_support_galileo;
    capabilities.gnss.beidou =
        program.config.assistance_data.beidou && !program.config.assistance_data.no_support_beidou;

    capabilities.gnss.gps_cap     = lpp::default_gnss_capability();
    capabilities.gnss.glonass_cap = lpp::default_gnss_capability();
    capabilities.gnss.galileo_cap = lpp::default_gnss_capability();
    capabilities.gnss.beidou_cap  = lpp::default_gnss_capability();

    auto const& ad = program.config.assistance_data;
    if (ad.cap_gps_standalone) capabilities.gnss.gps_cap.standalone = true;
    if (ad.cap_glo_ue_based_only) capabilities.gnss.glonass_cap.ue_assisted = false;
    if (ad.cap_gal_ue_based_only) capabilities.gnss.galileo_cap.ue_assisted = false;
    if (ad.cap_gps_no_ha_modes) capabilities.gnss.gps_cap.ha_modes = false;

    capabilities.gnss.limited_signals = ad.cap_limited_signals;

    capabilities.common.velocity             = ad.cap_velocity;
    capabilities.common.reference_location   = ad.cap_ref_location;
    capabilities.common.location_coord_types = ad.cap_location_coord_types;
    capabilities.common.no_ecid              = ad.cap_no_ecid;

    if (program.config.assistance_data.type == lpp::PeriodicRequestAssistanceData::Type::OSR) {
        capabilities.assistance_data.osr = true;
    } else if (program.config.assistance_data.type ==
               lpp::PeriodicRequestAssistanceData::Type::SSR) {
        capabilities.assistance_data.ssr = true;
    }

    capabilities.assistance_data.unsolicited_periodic =
        program.config.assistance_data.unsolicited_periodic;
    capabilities.assistance_data.gps_no_ssr           = ad.cap_gps_no_ssr;
    capabilities.assistance_data.limited_bias_signals = ad.cap_limited_bias_signals;

    program.lpp_clients[0]->set_capabilities(capabilities);

    program.lpp_clients[0]->set_hack_bad_transaction_initiator(
        program.config.location_server.hack_bad_transaction_initiator);
    program.lpp_clients[0]->set_hack_never_send_abort(
        program.config.location_server.hack_never_send_abort);
    program.lpp_clients[0]->set_hack_server_initiated_push(
        program.config.location_server.hack_server_initiated_push);
    program.lpp_clients[0]->set_disable_sequence_number(
        program.config.location_server.disable_sequence_number);
    if (program.config.location_information.fixed_sequence_number) {
        program.lpp_clients[0]->set_fixed_sequence_number(
            *program.config.location_information.fixed_sequence_number);
    }
}

static void process_input(Program& program, InputContext& p, InputFormat formats,
                          uint8_t const* buffer, size_t count, uint64_t tag) {
    VERBOSEF("input %s: %zu bytes", p.name.c_str(), count);
#if !defined(DISABLE_VERBOSE)
    if (loglet::is_module_level_enabled(LOGLET_CURRENT_MODULE, loglet::Level::Verbose)) {
        char print_buffer[512];
        for (size_t i = 0; i < count;) {
            int print_count = 0;
            for (size_t j = 0; j < 16; j++) {
                if (i + j < count) {
                    print_count += snprintf(print_buffer + print_count,
                                            sizeof(print_buffer) - static_cast<size_t>(print_count),
                                            "%02X ", buffer[i + j]);
                } else {
                    print_count +=
                        snprintf(print_buffer + print_count,
                                 sizeof(print_buffer) - static_cast<size_t>(print_count), "   ");
                }
            }
            for (size_t j = 0; j < 16; j++) {
                if (i + j < count) {
                    print_count += snprintf(print_buffer + print_count,
                                            sizeof(print_buffer) - static_cast<size_t>(print_count),
                                            "%c", isprint(buffer[i + j]) ? buffer[i + j] : '.');
                }
            }

            TRACEF("%s", print_buffer);
            i += 16;
        }
    }
#endif

    if (p.nmea && (formats & INPUT_FORMAT_NMEA) != 0) {
        p.nmea->append(buffer, count);
        for (;;) {
            auto message = p.nmea->try_parse();
            if (!message) break;
            if (p.input->entry.discard_errors &&
                dynamic_cast<format::nmea::ErrorMessage*>(message.get()))
                continue;
            if (p.input->entry.discard_unknowns &&
                dynamic_cast<format::nmea::UnsupportedMessage*>(message.get()))
                continue;
            if (p.input->entry.print) message->print();
            program.stream.push(std::move(message), tag);
        }
    }

    if (p.rtcm && (formats & INPUT_FORMAT_RTCM) != 0) {
        p.rtcm->append(buffer, count);
        for (;;) {
            auto message = p.rtcm->try_parse();
            if (!message) break;
            if (p.input->entry.discard_errors &&
                dynamic_cast<format::rtcm::ErrorMessage*>(message.get()))
                continue;
            if (p.input->entry.discard_unknowns &&
                dynamic_cast<format::rtcm::UnsupportedMessage*>(message.get()))
                continue;
            if (p.input->entry.print) message->print();
            program.stream.push(std::move(message), tag);
        }
    }

    if (p.ubx && (formats & INPUT_FORMAT_UBX) != 0) {
        p.ubx->append(buffer, count);
        for (;;) {
            auto message = p.ubx->try_parse();
            if (!message) break;
            if (p.input->entry.discard_unknowns &&
                dynamic_cast<format::ubx::UnsupportedMessage*>(message.get()))
                continue;
            if (p.input->entry.print) message->print();
            program.stream.push(std::move(message), tag);
        }
    }

    if (p.ctrl && (formats & INPUT_FORMAT_CTRL) != 0) {
        p.ctrl->append(buffer, count);
        for (;;) {
            auto message = p.ctrl->try_parse();
            if (!message) break;
            if (p.input->entry.print) message->print();
            program.stream.push(std::move(message), tag);
        }
    }

    if (p.lpp_uper && (formats & INPUT_FORMAT_LPP_UPER) != 0) {
        p.lpp_uper->append(buffer, count);
        for (;;) {
            auto message = p.lpp_uper->try_parse();
            if (!message) break;

            auto lpp_message = lpp::Message{message};
            if (p.input->entry.print) {
                lpp::print(lpp_message);
            }
            program.stream.push(std::move(lpp_message), tag);
        }
    }

    if (p.lpp_uper_pad && (formats & INPUT_FORMAT_LPP_UPER_PAD) != 0) {
        p.lpp_uper_pad->append(buffer, count);
        for (;;) {
            auto message = p.lpp_uper_pad->try_parse_provide_assistance_data();
            if (!message) break;

            if (p.input->entry.print) {
                lpp::print(message);
            }

            lpp::destroy(message);
        }
    }

    if (p.raw) {
        program.stream.push(RawMessage{buffer, count}, tag);
    }
}

static void create_io_from_config(Program& program) {
    auto& config = program.config;
    create_streams(config.streams_config, program.stream_registry);

    auto& inputs_cfg                               = config.inputs_config;
    program.input.disable_pipe_buffer_optimization = inputs_cfg.disable_pipe_buffer_optimization;
    program.input.shutdown_on_complete             = inputs_cfg.shutdown_on_complete;
    program.input.shutdown_delay                   = inputs_cfg.shutdown_delay;

    for (auto const& entry : inputs_cfg.inputs) {
        if (entry.type == "tbin") continue;  // handled below as merged group
        auto input = create_input(entry, program.stream_registry);
        if (!input) continue;
        InputInterface iface;
        iface.entry     = entry;
        iface.interface = std::move(input);
        program.input.inputs.push_back(std::move(iface));
    }

    // Merge all tbin inputs into a single TbinInput so messages are delivered
    // in strict timestamp order across all files. Each file retains its own format.
    {
        std::vector<TbinInput::Source> sources;
        InputEntry                     representative;
        bool                           realtime = false;

        for (auto const& entry : inputs_cfg.inputs) {
            if (entry.type != "tbin") continue;
            if (!entry.options.count("path")) continue;
            if (sources.empty())
                representative = entry;
            else
                representative.format |= entry.format;
            int64_t shift_us = 0;
            if (entry.options.count("shift"))
                shift_us = static_cast<int64_t>(std::stod(entry.options.at("shift")) * 1000000.0);
            sources.push_back({entry.options.at("path"), entry.format, shift_us});
            if (entry.options.count("realtime") &&
                (entry.options.at("realtime") == "true" || entry.options.at("realtime").empty()))
                realtime = true;
        }

        if (!sources.empty()) {
            auto tbin = std::make_unique<TbinInput>(sources, realtime);
            // Apply stop time (ISO8601 or unix timestamp in seconds)
            for (auto const& entry : inputs_cfg.inputs) {
                if (entry.type != "tbin") continue;
                if (entry.options.count("stop")) {
                    auto stop_s = std::stod(entry.options.at("stop"));
                    tbin->set_stop_time_us(static_cast<int64_t>(stop_s * 1000000.0));
                    break;
                }
            }
            InputInterface iface;
            iface.entry     = representative;
            iface.interface = std::move(tbin);
            program.input.inputs.push_back(std::move(iface));
        }
    }

    auto& outputs_cfg = config.outputs_config;
    for (auto const& entry : outputs_cfg.outputs) {
        auto output = create_output(entry, program.stream_registry);
        if (!output) continue;
        OutputInterface oface;
        oface.entry             = entry;
        oface.initial_interface = std::move(output);
        program.output.outputs.push_back(std::move(oface));
    }

    // Register tags
    auto& registry = global_tag_registry();
    for (auto& input : program.input.inputs) {
        for (auto& tag : input.entry.tags)
            registry.register_tag(tag, "Custom input tag", "custom");
    }
    for (auto& output : program.output.outputs) {
        for (auto const& tag : output.entry.include_tags)
            registry.register_tag(tag, "Custom output tag", "custom");
        for (auto const& tag : output.entry.exclude_tags)
            registry.register_tag(tag, "Custom output tag", "custom");
    }
#ifdef INCLUDE_GENERATOR_RTCM
    if (!config.lpp2rtcm.output_tag.empty())
        registry.register_tag(config.lpp2rtcm.output_tag, "lpp2rtcm output tag", "custom");
#endif
#ifdef INCLUDE_GENERATOR_SPARTN
    if (!config.lpp2spartn.output_tag.empty())
        registry.register_tag(config.lpp2spartn.output_tag, "lpp2spartn output tag", "custom");
#endif
#ifdef INCLUDE_GENERATOR_TOKORO
    if (!config.tokoro.output_tag.empty())
        registry.register_tag(config.tokoro.output_tag, "tokoro output tag", "custom");
#endif
    if (!config.location_server.output_tag.empty())
        registry.register_tag(config.location_server.output_tag, "location server tag", "custom");

    program.lpp_tag = registry.get_tag(config.location_server.output_tag).value;
}

static void initialize_inputs(Program& program, ProgramInput& config) {
    for (auto& input : config.inputs) {
        format::nmea::Parser*    nmea{};
        format::rtcm::Parser*    rtcm{};
        format::ubx::Parser*     ubx{};
        format::ctrl::Parser*    ctrl{};
        format::lpp::UperParser* lpp_uper{};
        format::lpp::UperParser* lpp_uper_pad{};

        if ((input.entry.format & INPUT_FORMAT_NMEA) != 0)
            nmea = new format::nmea::Parser{input.entry.nmea_lf_only};
        if ((input.entry.format & INPUT_FORMAT_RTCM) != 0) rtcm = new format::rtcm::Parser{};
        if ((input.entry.format & INPUT_FORMAT_UBX) != 0) ubx = new format::ubx::Parser{};
        if ((input.entry.format & INPUT_FORMAT_CTRL) != 0) ctrl = new format::ctrl::Parser{};
        if ((input.entry.format & INPUT_FORMAT_LPP_UPER) != 0)
            lpp_uper = new format::lpp::UperParser{};
        if ((input.entry.format & INPUT_FORMAT_LPP_UPER_PAD) != 0)
            lpp_uper_pad = new format::lpp::UperParser{};

        std::stringstream tag_stream;
        for (size_t i = 0; i < input.entry.tags.size(); i++) {
            if (i > 0) tag_stream << ",";
            tag_stream << input.entry.tags[i];
        }

        auto tag_str = tag_stream.str();
        auto tag     = global_tag_registry().get_tag(input.entry.tags) |
                   global_tag_registry().get_tag("input");
        bool raw = (input.entry.format & INPUT_FORMAT_RAW) != 0;

        DEBUGF("input  %p: %s%s%s%s%s%s%s %s[%" PRIu64 "]", input.interface.get(),
               (input.entry.format & INPUT_FORMAT_UBX) ? "ubx " : "",
               (input.entry.format & INPUT_FORMAT_NMEA) ? "nmea " : "",
               (input.entry.format & INPUT_FORMAT_RTCM) ? "rtcm " : "",
               (input.entry.format & INPUT_FORMAT_CTRL) ? "ctrl " : "",
               (input.entry.format & INPUT_FORMAT_LPP_UPER) ? "lpp-uper " : "",
               (input.entry.format & INPUT_FORMAT_LPP_UPER_PAD) ? "lpp-uper-pad " : "",
               raw ? "raw " : "", tag_str.c_str(), tag);

        if (!nmea && !rtcm && !ubx && !ctrl && !lpp_uper && !lpp_uper_pad && !raw) {
            WARNF("skipping input '%s', no format specified",
                  input.interface->event_name().c_str());
            continue;
        }

        std::string event_name = input.interface->event_name();
        if (nmea) event_name += "+nmea";
        if (rtcm) event_name += "+rtcm";
        if (ubx) event_name += "+ubx";
        if (ctrl) event_name += "+ctrl";
        if (lpp_uper) event_name += "+lpp-uper";
        if (lpp_uper_pad) event_name += "+lpp-uper-pad";
        if (raw) event_name += "+raw";

        input.interface->set_event_name(event_name);

        if (program.input.shutdown_on_complete && !input.entry.exclude_from_shutdown) {
            program.active_inputs++;
            DEBUGF("registered input for shutdown tracking (active_inputs=%d)",
                   program.active_inputs.load());
            input.interface->on_complete = [&program]() {
                auto remaining = --program.active_inputs;
                DEBUGF("input completed (active_inputs=%d)", remaining);
                if (remaining == 0 && !program.shutdown_scheduled) {
                    program.shutdown_scheduled = true;
                    // In sync mode all data is already processed, no queues to drain
                    auto delay = program.stream.sync_mode() ? std::chrono::milliseconds(0) :
                                                              program.input.shutdown_delay;
                    if (delay.count() <= 0) {
                        INFOF("all inputs completed, interrupting scheduler");
                        program.scheduler.defer([](scheduler::Scheduler& s) {
                            s.interrupt();
                        });
                        return;
                    }

                    INFOF("all inputs completed, scheduling shutdown in %lld ms",
                          static_cast<long long>(delay.count()));
                    program.scheduler.defer([&program, delay](scheduler::Scheduler&) {
                        program.shutdown_task.reset(new scheduler::TimeoutTask(delay, [&program]() {
                            INFOF("shutdown timeout expired, interrupting scheduler");
                            program.scheduler.interrupt();
                        }));
                    });
                }
            };
        }

        auto context   = std::make_unique<InputContext>();
        context->name  = std::move(event_name);
        context->input = &input;
        context->raw   = raw;
        if (nmea) context->nmea = std::unique_ptr<format::nmea::Parser>(nmea);
        if (rtcm) context->rtcm = std::unique_ptr<format::rtcm::Parser>(rtcm);
        if (ubx) context->ubx = std::unique_ptr<format::ubx::Parser>(ubx);
        if (ctrl) context->ctrl = std::unique_ptr<format::ctrl::Parser>(ctrl);
        if (lpp_uper) context->lpp_uper = std::unique_ptr<format::lpp::UperParser>(lpp_uper);
        if (lpp_uper_pad)
            context->lpp_uper_pad = std::unique_ptr<format::lpp::UperParser>(lpp_uper_pad);

        auto context_ptr = context.get();
        program.input_contexts.push_back(std::move(context));

        if (auto* tbin = dynamic_cast<TbinInput*>(input.interface.get())) {
            // TbinInput delivers per-message format via format_callback
            tbin->format_callback = [context_ptr, &program, tag](TbinInput&, InputFormat fmt,
                                                                 uint8_t* buf, size_t len) {
                process_input(program, *context_ptr, fmt, buf, len, tag);
            };
            (void)input.interface->schedule(program.scheduler);
            program.input_stages.push_back(nullptr);  // placeholder to keep indices aligned
        } else {
            auto stage = std::unique_ptr<InputStage>(
                new InterfaceInputStage(std::move(input.interface), input.entry.format));
            stage->callback = [context_ptr, &program, tag](InputFormat    format,
                                                           uint8_t const* buffer, size_t length) {
                process_input(program, *context_ptr, format, buffer, length, tag);
            };
            (void)stage->schedule(program.scheduler);
            program.input_stages.push_back(std::move(stage));
        }
    }
}

static void initialize_outputs(Program& program, ProgramOutput& config) {
    VSCOPE_FUNCTION();

    bool lpp_xer_output      = false;
    bool lpp_uper_output     = false;
    bool lpp_uper_raw_output = false;
    bool lpp_jer_output      = false;
    bool supl_jer_output     = false;
    bool nmea_output         = false;
    bool ubx_output          = false;
    bool ctrl_output         = false;
    // TODO(ewasjon): bool spartn_output   = false;
    bool rtcm_output = false;
    bool raw_output  = false;
#ifdef DATA_TRACING
    bool possib_output = false;
#endif
    bool location_output = false;
    bool test_output     = false;
    for (auto& output : config.outputs) {
        if (!output.initial_interface) continue;

        std::stringstream itag_stream;
        for (size_t i = 0; i < output.entry.include_tags.size(); i++) {
            if (i > 0) itag_stream << ",";
            itag_stream << output.entry.include_tags[i];
        }

        auto itag_str = itag_stream.str();

        std::stringstream otag_stream;
        for (size_t i = 0; i < output.entry.exclude_tags.size(); i++) {
            if (i > 0) otag_stream << ",";
            otag_stream << output.entry.exclude_tags[i];
        }

        auto otag_str = otag_stream.str();

        output.include_tag_mask = global_tag_registry().get_tag(output.entry.include_tags);
        output.exclude_tag_mask = global_tag_registry().get_tag(output.entry.exclude_tags);
        DEBUGF("output: %-14s %s%s%s%s%s%s%s%s%s%s%s%s%s%s | include=%s[%s] | exclude=%s[%s] | "
               "stages=%s",
               output.initial_interface.get()->name(),
               (output.entry.format & OUTPUT_FORMAT_UBX) ? "ubx " : "",
               (output.entry.format & OUTPUT_FORMAT_NMEA) ? "nmea " : "",
               (output.entry.format & OUTPUT_FORMAT_SPARTN) ? "spartn " : "",
               (output.entry.format & OUTPUT_FORMAT_RTCM) ? "rtcm " : "",
               (output.entry.format & OUTPUT_FORMAT_CTRL) ? "ctrl " : "",
               (output.entry.format & OUTPUT_FORMAT_LPP_XER) ? "lpp-xer " : "",
               (output.entry.format & OUTPUT_FORMAT_LPP_UPER) ? "lpp-uper " : "",
               (output.entry.format & OUTPUT_FORMAT_LPP_UPER_RAW) ? "lpp-uper-raw " : "",
               (output.entry.format & OUTPUT_FORMAT_LPP_JER) ? "lpp-jer " : "",
               (output.entry.format & OUTPUT_FORMAT_SUPL_JER) ? "supl-jer " : "",
               (output.entry.format & OUTPUT_FORMAT_LFR) ? "lfr " : "",
               (output.entry.format & OUTPUT_FORMAT_POSSIB) ? "possib " : "",
               (output.entry.format & OUTPUT_FORMAT_LOCATION) ? "location " : "",
               (output.entry.format & OUTPUT_FORMAT_TEST) ? "test " : "", itag_str.c_str(),
               tags::to_string(output.include_tag_mask).c_str(), otag_str.c_str(),
               tags::to_string(output.exclude_tag_mask).c_str());

        if (output.lpp_xer_support()) lpp_xer_output = true;
        if (output.lpp_uper_support()) lpp_uper_output = true;
        if (output.lpp_uper_raw_support()) lpp_uper_raw_output = true;
        if (output.lpp_jer_support()) lpp_jer_output = true;
        if (output.supl_jer_support()) supl_jer_output = true;
        if (output.nmea_support()) nmea_output = true;
        if (output.ubx_support()) ubx_output = true;
        if (output.ctrl_support()) ctrl_output = true;
        // TODO(ewasjon): if (output.spartn_support()) spartn_output = true;
        if (output.rtcm_support()) rtcm_output = true;
        if (output.raw_support()) raw_output = true;
#ifdef DATA_TRACING
        if (output.possib_support()) possib_output = true;
#endif
        if (output.location_support()) location_output = true;
        if (output.test_support()) test_output = true;

        auto last_stage = std::unique_ptr<OutputStage>(
            new InterfaceOutputStage(std::move(output.initial_interface)));
        output.stage = std::move(last_stage);

        ASSERT(output.stage, "stage is null");
        if (!output.stage->schedule(program.scheduler)) {
            ERRORF("failed to schedule output");
        }
    }

    if (lpp_xer_output) program.stream.add_inspector<LppXerOutput>(config);
    if (lpp_uper_output) program.stream.add_inspector<LppUperOutput>(config);
    if (lpp_uper_raw_output) program.stream.add_inspector<LppUperRawOutput>(config);
    if ((lpp_jer_output || supl_jer_output) && !lpp::Session::jer_supported()) {
        WARNF("lpp-jer/supl-jer output requested but JER support is disabled in this build");
    }
    if (lpp_jer_output) program.stream.add_inspector<LppJerOutput>(config);
    if (supl_jer_output) program.stream.add_inspector<SuplJerOutput>(config);
    if (nmea_output) program.stream.add_inspector<NmeaOutput>(config);
    if (ubx_output) program.stream.add_inspector<UbxOutput>(config);
    if (rtcm_output) program.stream.add_inspector<RtcmOutput>(config);
    if (raw_output) program.stream.add_inspector<RawOutput>(config);
    if (ctrl_output) program.stream.add_inspector<CtrlOutput>(config);
#ifdef DATA_TRACING
    if (possib_output) program.stream.add_inspector<PossibOutput>(config);
#endif
    if (location_output) program.stream.add_inspector<LocationOutput>(program);
    if (test_output)
        test_outputer(program.scheduler, config, global_tag_registry().get_tag("test"));
}

static void setup_print_inspectors(Program& program) {
    VSCOPE_FUNCTION();

    bool nmea_print = false;
    bool ubx_print  = false;
    bool rtcm_print = false;
    bool ctrl_print = false;
#if defined(INCLUDE_GENERATOR_TOKORO)
    bool agnss_print = false;
#endif

    for (auto& print : program.config.print.prints) {
        print.include_tag_mask = global_tag_registry().get_tag(print.include_tags);
        print.exclude_tag_mask = global_tag_registry().get_tag(print.exclude_tags);

        if (print.nmea_support()) nmea_print = true;
        if (print.ubx_support()) ubx_print = true;
        if (print.rtcm_support()) rtcm_print = true;
        if (print.ctrl_support()) ctrl_print = true;
#if defined(INCLUDE_GENERATOR_TOKORO)
        if (print.agnss_support()) agnss_print = true;
#endif
    }

    if (nmea_print) program.stream.add_inspector<NmeaPrint>(program.config.print);
    if (ubx_print) program.stream.add_inspector<UbxPrint>(program.config.print);
    if (rtcm_print) program.stream.add_inspector<RtcmPrint>(program.config.print);
    if (ctrl_print) program.stream.add_inspector<CtrlPrint>(program.config.print);
#if defined(INCLUDE_GENERATOR_TOKORO)
    if (agnss_print) program.stream.add_inspector<MissingEphemerisPrint>(program.config.print);
#endif
}

static void setup_location_stream(Program& program) {
    if (program.config.location_information.use_ubx_location) {
        if (!program.has_ubx_parsers()) {
            WARNF("location from UBX enabled but no UBX input is configured");
        }

        DEBUGF("location from UBX enabled");
        program.stream.add_inspector<UbxLocation>(program.config.location_information);
    }

    if (program.config.location_information.use_nmea_location) {
        if (!program.has_nmea_parsers()) {
            WARNF("location from NMEA enabled but no NMEA input is configured");
        }

        DEBUGF("location from NMEA enabled");
        program.stream.add_consumer<NmeaLocation>(program.config.location_information);
    }

    program.stream.add_inspector<LocationCollector>(program);
    program.stream.add_inspector<MetricsCollector>(program);
}

static void setup_control_stream(Program& program) {
    if (!program.has_ctrl_parsers()) {
        DEBUGF("no input with control messages, control messages will be ignored");
        return;
    }

    auto ctrl_events = program.stream.add_inspector<CtrlEvents>();
    if (!ctrl_events) {
        WARNF("failed to create control events inspector, control messages will be ignored");
        return;
    }

    ctrl_events->on_cell_id = [&program](format::ctrl::CellId const& cell) {
        supl::Cell new_cell{};
        if (cell.is_nr()) {
            new_cell = supl::Cell::nr(cell.mcc(), cell.mnc(), cell.tac(), cell.cell());
        } else {
            new_cell = supl::Cell::lte(cell.mcc(), cell.mnc(), cell.tac(), cell.cell());
        }

        auto cell_changed = !program.cell || (*program.cell.get() != new_cell);
        program.cell.reset(new supl::Cell(new_cell));

        if (new_cell.type == supl::Cell::Type::GSM) {
            WARNF("GSM is not supported");
        } else if (new_cell.type == supl::Cell::Type::LTE) {
            INFOF("cell: LTE %" PRIi64 ":%" PRIi64 ":%" PRIi64 ":%" PRIu64 " %s",
                  new_cell.data.lte.mcc, new_cell.data.lte.mnc, new_cell.data.lte.tac,
                  new_cell.data.lte.ci, cell_changed ? "(changed)" : "");
        } else if (new_cell.type == supl::Cell::Type::NR) {
            INFOF("cell: NR %" PRIi64 ":%" PRIi64 ":%" PRIi64 ":%" PRIu64 " %s",
                  new_cell.data.nr.mcc, new_cell.data.nr.mnc, new_cell.data.nr.tac,
                  new_cell.data.nr.ci, cell_changed ? "(changed)" : "");
        } else {
            WARNF("unsupported cell type");
        }

        if (!program.initial_cell && program.config.assistance_data.wait_for_cell) {
            INFOF("found initial cell");
            program.initial_cell.reset(new supl::Cell(new_cell));
        }

        if (cell_changed && program.cell) {
            if (!program.assistance_data_session.is_valid()) {
                WARNF("cell id received, but no assistance data session is active");
                return;
            } else if (program.lpp_clients.empty()) {
                WARNF("cell id received, but no client is active (--ls-disable is set)");
                return;
            }

            if (!program.lpp_clients[0]->update_assistance_data(program.assistance_data_session,
                                                                *program.cell.get())) {
                WARNF("failed to update assistance data with new cell");
            }
        }
    };

    ctrl_events->on_identity_imsi = [&program](format::ctrl::IdentityImsi const& identity) {
        if (program.identity) {
            WARNF("identity already set, ignoring new identity");
            return;
        }

        program.identity = std::unique_ptr<supl::Identity>(
            new supl::Identity(supl::Identity::imsi(identity.imsi())));
    };
}

static void setup_fake_location(Program& program) {
    program.fake_location_task = std::unique_ptr<scheduler::PeriodicTask>(
        new scheduler::PeriodicTask{std::chrono::seconds(1)});
    program.fake_location_task->callback = [&program]() {
        DEBUGF("generate fake location information");
        lpp::LocationInformation info{};
        info.time     = ts::Tai::now();
        info.location = lpp::LocationShape::ha_ellipsoid_altitude_with_uncertainty(
            program.config.location_information.fake.latitude,
            program.config.location_information.fake.longitude,
            program.config.location_information.fake.altitude,
            lpp::HorizontalAccuracy::from_1sigma(1, 1, 0), lpp::VerticalAccuracy::from_1sigma(1));
        program.stream.push(std::move(info));
    };

    INFOF("enable fake location information");
    if (!program.fake_location_task->schedule(program.scheduler)) {
        ERRORF("failed to schedule fake location information generation");
    }
}

static void setup_lpp2osr(UNUSED Program& program) {
#if defined(INCLUDE_GENERATOR_RTCM)
    if (program.config.lpp2rtcm.enabled) {
        program.stream.add_inspector<Lpp2Rtcm>(program.output, program.config.lpp2rtcm,
                                               program.scheduler);
    }

    if (program.config.lpp2frame_rtcm.enabled) {
        program.stream.add_inspector<Lpp2FrameRtcm>(program.output, program.config.lpp2frame_rtcm);
    }

    if (program.config.lpp2eph.enabled) {
        auto tag = global_tag_registry().get_tag("lpp2eph");
        program.stream.add_inspector<Lpp2Eph>(program.config.lpp2eph, tag);
    }

    if (program.config.ubx2eph.enabled) {
        auto tag = global_tag_registry().get_tag("ubx2eph");
        program.stream.add_inspector<Ubx2Eph>(program.config.ubx2eph, tag);
    }

    if (program.config.rtcm2eph.enabled) {
        auto tag = global_tag_registry().get_tag("rtcm2eph");
        program.stream.add_inspector<Rtcm2Eph>(program.config.rtcm2eph, tag);
    }
#endif
}

static void setup_lpp2spartn(UNUSED Program& program) {
#if defined(INCLUDE_GENERATOR_SPARTN)
    if (program.config.lpp2spartn.enabled) {
        program.stream.add_inspector<Lpp2Spartn>(program.output, program.config.lpp2spartn);
    }
#endif
}

static void setup_tokoro(UNUSED Program& program) {
#if defined(INCLUDE_GENERATOR_TOKORO)
    if (program.config.tokoro.enabled) {
        if (!program.config.ubx2eph.enabled && !program.config.rtcm2eph.enabled &&
            !program.config.lpp2eph.enabled) {
            WARNF("tokoro enabled but ubx2eph, rtcm2eph, and lpp2eph are all disabled - no "
                  "ephemeris will be available");
        }
        auto tokoro = program.stream.add_inspector<Tokoro>(program.output, program.config.tokoro,
                                                           program.scheduler);
        program.stream.add_inspector<TokoroEphemerisGps>(*tokoro);
        program.stream.add_inspector<TokoroEphemerisGal>(*tokoro);
        program.stream.add_inspector<TokoroEphemerisBds>(*tokoro);
        program.stream.add_inspector<TokoroEphemerisGlo>(*tokoro);
        program.stream.add_inspector<TokoroEphemerisQzs>(*tokoro);
        program.stream.add_inspector<TokoroLocation>(*tokoro);

#ifdef ENABLE_TOKORO_SNAPSHOT
        if (program.config.tokoro.record_snapshot) {
            auto recorder =
                std::make_shared<TokoroSnapshot>(program.config.tokoro.record_snapshot_dir,
                                                 program.config.tokoro.record_snapshot_rate);
            tokoro->set_recorder(recorder);
        }
#endif
    }
#endif
}

static void apply_ubx_config(Program& program) {
    if (program.config.ubx_config.interfaces.empty()) {
        return;
    }

    INFOF("applying UBX configuration at startup");
    UbxConfigApplicator applicator(program.config.ubx_config, program.scheduler);

    if (!applicator.apply_configurations()) {
        WARNF("failed to apply some UBX configurations");
    }

    if (program.config.ubx_config.apply_and_exit) {
        INFOF("UBX configuration applied, exiting as requested");
        exit(0);
    }
}

#if defined(INCLUDE_GENERATOR_TOKORO)
static bool setup_agnss(Program& program) {
    if (program.config.agnss.imsi) {
        program.agnss_identity = std::unique_ptr<supl::Identity>(
            new supl::Identity(supl::Identity::imsi(*program.config.agnss.imsi)));
    } else if (program.config.agnss.msisdn) {
        program.agnss_identity = std::unique_ptr<supl::Identity>(
            new supl::Identity(supl::Identity::msisdn(*program.config.agnss.msisdn)));
    } else if (program.config.agnss.ipv4) {
        uint8_t ipv4[4];
        if (inet_pton(AF_INET, program.config.agnss.ipv4->c_str(), ipv4) != 1) {
            ERRORF("invalid A-GNSS IPv4 address: %s", program.config.agnss.ipv4->c_str());
            return false;
        }
        program.agnss_identity =
            std::unique_ptr<supl::Identity>(new supl::Identity(supl::Identity::ipv4(ipv4)));
    }

    if (!program.agnss_identity && !program.identity) {
        ERRORF("identity is required for A-GNSS client");
        return false;
    }
    if (!program.cell) {
        ERRORF("cell information is required for A-GNSS client");
        return false;
    }
    return true;
}
#endif

int main(int argc, char** argv) {
    loglet::initialize();

#if defined(FORCE_LOG_LEVEL_TRACE)
    loglet::set_level(loglet::Level::Trace);
#elif defined(FORCE_LOG_LEVEL_VERBOSE)
    loglet::set_level(loglet::Level::Verbose);
#elif defined(FORCE_LOG_LEVEL_DEBUG)
    loglet::set_level(loglet::Level::Debug);
#elif defined(FORCE_LOG_LEVEL_INFO)
    loglet::set_level(loglet::Level::Info);
#elif defined(FORCE_LOG_LEVEL_NOTICE)
    loglet::set_level(loglet::Level::Notice);
#elif defined(FORCE_LOG_LEVEL_WARNING)
    loglet::set_level(loglet::Level::Warning);
#elif defined(FORCE_LOG_LEVEL_ERROR)
    loglet::set_level(loglet::Level::Error);
#endif

    INFOF("S3LC Client %s", CLIENT_VERSION);
    INFOF("  Commit: %s%s (%s)", GIT_COMMIT_HASH, GIT_DIRTY ? "-dirty" : "", GIT_BRANCH);
    INFOF("  Built: %s [%s]", BUILD_DATE, BUILD_TYPE);
    INFOF("  Compiler: %s", BUILD_COMPILER);
    INFOF("  Platform: %s (%s)", BUILD_SYSTEM, BUILD_ARCH);
    INFOF("  Arguments:");
    for (int i = 0; i < argc; i++) {
        INFOF("    [%d]: %s", i, argv[i]);
    }

    Config config{};

    // Register IO types and formats before config_parse calls setup()
    io_registry::register_input_type(make_stdin_input_type());
    io_registry::register_input_type(make_file_input_type());
    io_registry::register_input_type(make_serial_input_type());
    io_registry::register_input_type(make_tcp_client_input_type());
    io_registry::register_input_type(make_tcp_server_input_type());
    io_registry::register_input_type(make_udp_server_input_type());
    io_registry::register_input_type(make_stream_ref_input_type());
    io_registry::register_input_type(make_tbin_input_type());

    io_registry::register_output_type(make_stdout_output_type());
    io_registry::register_output_type(make_file_output_type());
    io_registry::register_output_type(make_tcp_server_output_type());
    io_registry::register_output_type(make_serial_output_type());
    io_registry::register_output_type(make_tcp_client_output_type());
    io_registry::register_output_type(make_udp_client_output_type());
    io_registry::register_output_type(make_stream_ref_output_type());

    io_registry::register_input_format({"ubx", INPUT_FORMAT_UBX, ""});
    io_registry::register_input_format({"nmea", INPUT_FORMAT_NMEA, ""});
    io_registry::register_input_format({"rtcm", INPUT_FORMAT_RTCM, ""});
    io_registry::register_input_format({"ctrl", INPUT_FORMAT_CTRL, ""});
    io_registry::register_input_format({"lpp-uper", INPUT_FORMAT_LPP_UPER, ""});
    io_registry::register_input_format({"lpp-uper-pad", INPUT_FORMAT_LPP_UPER_PAD, ""});
    io_registry::register_input_format({"raw", INPUT_FORMAT_RAW, ""});

    io_registry::register_output_format({"ubx", OUTPUT_FORMAT_UBX});
    io_registry::register_output_format({"nmea", OUTPUT_FORMAT_NMEA});
    io_registry::register_output_format({"rtcm", OUTPUT_FORMAT_RTCM});
    io_registry::register_output_format({"ctrl", OUTPUT_FORMAT_CTRL});
    io_registry::register_output_format({"lpp-xer", OUTPUT_FORMAT_LPP_XER});
    io_registry::register_output_format({"lpp-uper", OUTPUT_FORMAT_LPP_UPER});
    io_registry::register_output_format({"lpp-uper-raw", OUTPUT_FORMAT_LPP_UPER_RAW});
    io_registry::register_output_format({"lpp-jer", OUTPUT_FORMAT_LPP_JER});
    io_registry::register_output_format({"supl-jer", OUTPUT_FORMAT_SUPL_JER});
    io_registry::register_output_format({"spartn", OUTPUT_FORMAT_SPARTN});
    io_registry::register_output_format({"lfr", OUTPUT_FORMAT_LFR});
    io_registry::register_output_format({"possib", OUTPUT_FORMAT_POSSIB});
    io_registry::register_output_format({"location", OUTPUT_FORMAT_LOCATION});
    io_registry::register_output_format({"raw", OUTPUT_FORMAT_RAW});

    if (!config_parse(argc, argv, &config)) {
        return 1;
    }

    loglet::set_level(config.logging.log_level);
    loglet::set_color_enable(config.logging.color);
    loglet::set_always_flush(config.logging.flush);
    loglet::set_hide_identity(config.logging.hide_identity);
    loglet::set_hide_key_material(!config.logging.show_key_material);
    if (config.logging.show_key_material) {
        WARNF("--log-show-key-material: key and authentication material will be visible in logs "
              "and lpp-jer/supl-jer output");
    }
    lpp::Session::set_trace_format(config.logging.lpp_trace_jer ? lpp::Session::TraceFormat::Jer :
                                                                  lpp::Session::TraceFormat::Xer);
    loglet::set_report_errors(config.logging.report_errors);
    loglet::set_use_stderr(config.logging.use_stderr);

    if (config.logging.log_file) {
        FILE* log_fp = nullptr;
        auto  log_fd = ::open(config.logging.log_file->c_str(),
                              O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
        if (log_fd >= 0) {
            log_fp = fdopen(log_fd, "w");
            if (!log_fp) ::close(log_fd);
        }
        if (!log_fp) {
            ERRORF("failed to open log file: %s", config.logging.log_file->c_str());
            return 1;
        }
        loglet::set_output_file(log_fp);
        loglet::set_always_flush(true);
    }

    for (auto const& entry : config.logging.module_levels) {
        auto const& name    = entry.first;
        auto const& level   = entry.second;
        auto        modules = loglet::get_modules(name);
        for (auto module : modules) {
            loglet::set_module_level(module, level);
        }
        if (modules.empty()) {
            ERRORF("unknown module(s): %s", name.c_str());
        }
    }

    if (config.logging.tree) {
        loglet::iterate_modules(
            [](loglet::LogModule const* module, int depth, void*) {
                char buffer[64];
                snprintf(buffer, sizeof(buffer), "%*s%s", depth * 2, "", module->name);
                INFOF("%-20s %s%s%s%s%s%s%s%s", buffer,
                      loglet::is_module_level_enabled(module, loglet::Level::Trace) ? "T" : ".",
                      loglet::is_module_level_enabled(module, loglet::Level::Verbose) ? "V" : ".",
                      loglet::is_module_level_enabled(module, loglet::Level::Debug) ? "D" : ".",
                      loglet::is_module_level_enabled(module, loglet::Level::Info) ? "I" : ".",
                      loglet::is_module_level_enabled(module, loglet::Level::Notice) ? "N" : ".",
                      loglet::is_module_level_enabled(module, loglet::Level::Warning) ? "W" : ".",
                      loglet::is_module_level_enabled(module, loglet::Level::Error) ? "E" : ".",
                      loglet::is_module_level_enabled(module, loglet::Level::Disabled) ? "#" : ".");
            },
            nullptr);
    }

    config_dump(&config);

    Program program{};
    program.config = std::move(config);
    scheduler::SchedulerGuard scheduler_guard{program.scheduler};

#ifdef DATA_TRACING
    if (program.config.data_tracing.enabled) {
        datatrace::initialize(
            program.config.data_tracing.device, program.config.data_tracing.server,
            program.config.data_tracing.port, program.config.data_tracing.username,
            program.config.data_tracing.password, program.config.data_tracing.reliable);
        datatrace::set_ssr_data(!program.config.data_tracing.disable_ssr_data);
    }
#endif

    program.stream = streamline::System{program.scheduler};
    if (config.inputs_config.sync_mode) {
        program.stream.set_sync_mode(true);
    }
    program.is_disconnected = false;

    program.scheduler.set_max_events_per_wait(program.config.scheduler.max_events_per_wait);

    global_tag_registry().register_tag("input", "Input data", "custom");

    create_io_from_config(program);
    initialize_inputs(program, program.input);
    initialize_outputs(program, program.output);
    setup_print_inspectors(program);

    message_stats_start(program.stream, program.scheduler, program.config.message_stats_interval);

    if (program.config.lpp_static_repeat.enabled) {
        program.stream.add_inspector<LppStaticDataRepeat>(
            program.stream, program.lpp_tag, program.scheduler,
            std::chrono::seconds{program.config.lpp_static_repeat.interval});
    }

    // NTRIP source
    if (program.config.ntrip.enabled) {
        NtripSource::LocationProvider loc_provider;
        if (program.config.ntrip.position_mode == NtripConfig::PositionMode::Internal) {
            loc_provider = [&program]() {
                return program.latest_location_information;
            };
        }
        auto* rtcm_parser = new format::rtcm::Parser{};
        auto  rtcm_tag =
            global_tag_registry().get_tag("ntrip") | global_tag_registry().get_tag("input");
        auto ntrip = std::make_unique<NtripSource>(
            program.config.ntrip,
            [&program, rtcm_parser, rtcm_tag](uint8_t const* data, size_t len) {
                rtcm_parser->append(data, len);
                for (;;) {
                    auto msg = rtcm_parser->try_parse();
                    if (!msg) break;
                    program.stream.push(std::move(msg), rtcm_tag);
                }
            },
            std::move(loc_provider));
        (void)ntrip->schedule(program.scheduler);
        program.ntrip_source = std::move(ntrip);
        program.ntrip_parser = std::unique_ptr<format::rtcm::Parser>(rtcm_parser);
    }

    apply_ubx_config(program);

    setup_location_stream(program);
    DEBUGF("setup_location_stream() completed");
    setup_control_stream(program);
    DEBUGF("setup_control_stream() completed");

    setup_lpp2osr(program);
    DEBUGF("setup_lpp2osr() completed");
    setup_lpp2spartn(program);
    DEBUGF("setup_lpp2spartn() completed");
    setup_tokoro(program);
    DEBUGF("setup_tokoro() completed");

    if (program.config.location_information.fake.enabled) {
        setup_fake_location(program);
    }

#ifdef DATA_TRACING
    if (program.config.data_tracing.possib_log) {
        program.stream.add_inspector<LppPossibBuilder>(program.config.data_tracing.possib_wrap);
    }
#endif

    scheduler::PeriodicTask reconnect_task{std::chrono::seconds(15)};
    reconnect_task.set_event_name("lpp-reconnect");
    reconnect_task.callback = [&program]() {
        if (program.is_disconnected) {
            INFOF("reconnecting to LPP server");
            program.is_disconnected = false;
            program.lpp_clients[0]->schedule(&program.scheduler);
        }
    };

    if (program.config.location_server.enabled || program.config.agnss.enabled) {
        if (program.config.identity.wait_for_identity) {
            INFOF("waiting for identity");

            if (program.config.identity.imsi || program.config.identity.msisdn ||
                program.config.identity.ipv4) {
                WARNF("identity from command line will be ignored");
            }

            if (!program.has_ctrl_parsers()) {
                ERRORF("no input with control messages, cannot wait for identity");
                return 1;
            }

            program.scheduler.execute_while([&program] {
                return program.identity == nullptr;
            });
        }

        if (!program.identity) {
            if (program.config.identity.imsi) {
                program.identity = std::unique_ptr<supl::Identity>(
                    new supl::Identity(supl::Identity::imsi(*program.config.identity.imsi)));
            } else if (program.config.identity.msisdn) {
                program.identity = std::unique_ptr<supl::Identity>(
                    new supl::Identity(supl::Identity::msisdn(*program.config.identity.msisdn)));
            } else if (program.config.identity.ipv4) {
                uint8_t ipv4[4];
                if (inet_pton(AF_INET, program.config.identity.ipv4->c_str(), ipv4) != 1) {
                    ERRORF("invalid IPv4 address: %s", program.config.identity.ipv4->c_str());
                    return 1;
                }

                program.identity =
                    std::unique_ptr<supl::Identity>(new supl::Identity(supl::Identity::ipv4(ipv4)));
            } else {
                ERRORF("you must provide an identity");
                return 1;
            }
        }
    }

    if (program.config.location_server.enabled) {
        if (program.config.assistance_data.wait_for_cell) {
            INFOF("waiting for cell information");
            if (!program.has_ctrl_parsers()) {
                ERRORF("no input with control messages, cannot wait for cell information");
                return 1;
            }

            program.scheduler.execute_while([&program] {
                return !program.initial_cell;
            });
        } else {
            program.initial_cell.reset(new supl::Cell(program.config.assistance_data.cell));
            program.cell.reset(new supl::Cell(program.config.assistance_data.cell));
        }

        if (program.config.location_server.slp_host_cell) {
            if (!program.cell) {
                ERRORF("cell information is required when using --slp-host-cell");
                return 1;
            }

            // mcc/mnc are the first two members of every cell union variant, but
            // select by type to stay correct and self-documenting.
            uint64_t mcc;
            uint64_t mnc;
            switch (program.cell->type) {
            case supl::Cell::Type::GSM:
                mcc = program.cell->data.gsm.mcc;
                mnc = program.cell->data.gsm.mnc;
                break;
            case supl::Cell::Type::LTE:
                mcc = program.cell->data.lte.mcc;
                mnc = program.cell->data.lte.mnc;
                break;
            case supl::Cell::Type::NR:
                mcc = program.cell->data.nr.mcc;
                mnc = program.cell->data.nr.mnc;
                break;
            default:
                ERRORF("cell type is unknown, cannot generate host for --slp-host-cell");
                return 1;
            }

            // h-slp.mnc%03d.mcc%03d.pub.3gppnetwork.org
            char buffer[256];
            snprintf(buffer, sizeof(buffer),
                     "h-slp.mnc%03" PRIu64 ".mcc%03" PRIu64 ".pub.3gppnetwork.org", mnc, mcc);
            program.config.location_server.host = buffer;
            INFOF("generated host: \"%s\"", program.config.location_server.host.c_str());
        } else if (program.config.location_server.slp_host_imsi) {
            if (!program.identity) {
                ERRORF("identity information is required when using --slp-host-imsi");
                return 1;
            } else if (program.identity->type != supl::Identity::Type::IMSI) {
                ERRORF("identity must be of type IMSI when using --slp-host-imsi");
                return 1;
            }

            auto imsi   = program.identity->data.imsi;
            auto digits = std::to_string(imsi).size();
            if (digits < 6) {
                throw args::ValidationError("`imsi` must be at least 6 digits long");
            }

            uint64_t mcc = (imsi / static_cast<uint64_t>(std::pow(10, digits - 3))) % 1000;
            uint64_t mnc = (imsi / static_cast<uint64_t>(std::pow(10, digits - 6))) % 1000;

            // h-slp.mnc%03d.mcc%03d.pub.3gppnetwork.org
            char buffer[256];
            snprintf(buffer, sizeof(buffer),
                     "h-slp.mnc%03" PRIu64 ".mcc%03" PRIu64 ".pub.3gppnetwork.org", mnc, mcc);
            program.config.location_server.host = buffer;
            INFOF("generated host: \"%s\"", program.config.location_server.host.c_str());
        }

        ASSERT(program.identity, "identity must be set by now");
        ASSERT(program.cell, "cell must be set by now");
        auto client = new lpp::Client{
            *program.identity,
            *program.cell,
            program.config.location_server.host,
            program.config.location_server.port,
        };
        if (program.config.location_server.interface) {
            client->set_interface(*program.config.location_server.interface);
        }
        client->set_tls(program.config.location_server.tls);
        if (program.config.location_server.horacc)
            client->set_horacc(*program.config.location_server.horacc);
        program.lpp_clients.push_back(std::unique_ptr<lpp::Client>(client));

        client_initialize(program, *client);

        if (!reconnect_task.schedule(program.scheduler)) {
            ERRORF("failed to schedule reconnect task");
        }
        client->schedule(&program.scheduler);
    } else if (program.config.agnss.enabled && !program.config.assistance_data.wait_for_cell) {
        DEBUGF("[AGNSS] initializing cell for A-GNSS (location server disabled)");
        program.initial_cell.reset(new supl::Cell(program.config.assistance_data.cell));
        program.cell.reset(new supl::Cell(program.config.assistance_data.cell));
    }

    if (program.config.agnss.enabled) {
#if defined(INCLUDE_GENERATOR_TOKORO)
        if (!setup_agnss(program)) {
            return 1;
        }
        if (!program.cell) {
            WARNF("A-GNSS enabled but cell not set");
        } else {
            ASSERT(program.agnss_identity || program.identity, "at least one identity must be set");
            auto& identity = program.agnss_identity ? *program.agnss_identity : *program.identity;
            program.stream.add_inspector<AGnssProcessor>(
                program.config.agnss, identity, *program.cell, program.scheduler, program.stream);
        }
#else
        WARNF("A-GNSS enabled but Tokoro generator not included in build");
#endif
    }

    if (!program.stream_registry.schedule_all(program.scheduler)) {
        ERRORF("failed to schedule streams");
        return 1;
    }

    program.scheduler.execute();
    return 0;
}
