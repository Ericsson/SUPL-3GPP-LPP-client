#include "lpp/session.hpp"
#include "lpp.hpp"
#include "lpp/abort.hpp"
#include "lpp/redact.hpp"

#include <scheduler/scheduler.hpp>
#include <supl/end.hpp>
#include <supl/pos.hpp>
#include <supl/posinit.hpp>
#include <supl/response.hpp>
#include <supl/session.hpp>
#include <supl/start.hpp>

#include <jer/encode.hpp>

#include <external_warnings.hpp>
#include <version.hpp>

EXTERNAL_WARNINGS_PUSH
#include "Initiator.h"
#include "LPP-Message.h"
#include "LPP-TransactionID.h"
EXTERNAL_WARNINGS_POP

#include <chrono>
#include <sstream>

LOGLET_MODULE2(lpp, session);
LOGLET_MODULE2(lpp, print);
#undef LOGLET_CURRENT_MODULE
#define LOGLET_CURRENT_MODULE &LOGLET_MODULE_REF2(lpp, session)

namespace lpp {

static Session::TraceFormat gTraceFormat = Session::TraceFormat::Xer;

static std::string encode_lpp_message_trace(Message const& message) {
    if (gTraceFormat == Session::TraceFormat::Jer) {
        return Session::encode_lpp_message_jer(message, true);
    }
    return Session::encode_lpp_message_xer(message);
}

SessionTask::SessionTask(Session* session, int fd)
    : mFd(fd), mEvent{scheduler::ScheduledEvent::invalid()}, mSession(session), mScheduler(nullptr),
      mReadEnabled(false), mWriteEnabled(false), mErrorEnabled(false) {}

bool SessionTask::schedule(scheduler::Scheduler& scheduler) {
    if (mScheduler) {
        WARNF("session task: already scheduled");
        return false;
    }

    scheduler::EventInterest interests = scheduler::EventInterest::None;
    if (mReadEnabled) interests = interests | scheduler::EventInterest::Read;
    if (mWriteEnabled) interests = interests | scheduler::EventInterest::Write;
    if (mErrorEnabled) interests = interests | scheduler::EventInterest::Error;

    mEvent = scheduler.register_fd(
        mFd, interests,
        [this](scheduler::EventInterest triggered) {
            this->event(triggered);
        },
        "lpp-session");

    if (mEvent.valid()) {
        VERBOSEF("session task: scheduled");
        mScheduler = &scheduler;
        return true;
    } else {
        WARNF("session task: failed to register file descriptor");
        return false;
    }
}

bool SessionTask::cancel() {
    if (!mScheduler) {
        WARNF("session task: not scheduled");
        return false;
    }

    mScheduler->unregister(mEvent);
    mScheduler = nullptr;
    mEvent     = scheduler::ScheduledEvent::invalid();
    VERBOSEF("session task: cancelled");
    return true;
}

bool SessionTask::update(scheduler::Scheduler& scheduler, int fd, bool read, bool write,
                         bool error) {
    auto require_scheduling = false;
    if (mFd != fd) {
        VERBOSEF("session task: fd changed from %d to %d", mFd, fd);
        if (mFd != -1 && is_scheduled()) {
            VERBOSEF("session task: cancelling previous");
            if (!cancel()) {
                WARNF("session task: failed to cancel");
            }
        }

        mFd                = fd;
        require_scheduling = true;
    }

    if (mReadEnabled != read || mWriteEnabled != write || mErrorEnabled != error) {
        VERBOSEF("session task: read=%d, write=%d, error=%d", read, write, error);
        mReadEnabled  = read;
        mWriteEnabled = write;
        mErrorEnabled = error;

        if (mFd != -1 && is_scheduled()) {
            VERBOSEF("session task: cancelling previous");
            if (!cancel()) {
                WARNF("session task: failed to cancel");
            }
        }
        require_scheduling = true;
    }

    if (mFd != -1 && require_scheduling) {
        VERBOSEF("session task: rescheduling");
        if (!schedule(scheduler)) {
            WARNF("session task: failed to schedule");
            return false;
        }
        return true;
    } else {
        VERBOSEF("session task: nothing to schedule");
        return true;
    }
}

void SessionTask::event(scheduler::EventInterest triggered) {
    if (mSession) {
        if (triggered & scheduler::EventInterest::Read)
            mSession->process_read();
        else if (triggered & scheduler::EventInterest::Write)
            mSession->process_write();
        else if (triggered & scheduler::EventInterest::Error)
            mSession->process_error();
    }
}

Session::Session(Version version, supl::Identity identity, supl::Cell cell)
    : mState(State::UNKNOWN), mVersion(version), mIdentity(std::move(identity)),
      mInitialCell(std::move(cell)), mSession(nullptr), mTransactionId(1), mGenerationId(1),
      mSequenceNumber(0), mScheduler(nullptr), mTask(this, -1), mNextReadState(State::UNKNOWN),
      mNextWriteState(State::UNKNOWN), mNextErrorState(State::UNKNOWN),
      mHackServerInitiatedPush(false), mDisableSequenceNumber(false) {
    VSCOPE_FUNCTION();
}

Session::~Session() {
    VSCOPE_FUNCTION();
    if (mScheduler) {
        mTask.cancel();
    }
    if (mSession) {
        delete mSession;
        mSession = nullptr;
    }
}

static char const* state_to_string(State state) {
    switch (state) {
    case State::UNKNOWN: return "UNKNOWN";
    case State::CONNECT: return "CONNECT";
    case State::CONNECTING: return "CONNECTING";
    case State::CONNECTED: return "CONNECTED";
    case State::ConnectionFailed: return "CONNECTION_FAILED";
    case State::DISCONNECTED: return "DISCONNECTED";
    case State::SuplHandshakeSend: return "SUPL_HANDSHAKE_SEND";
    case State::SuplHandshakeRecv: return "SUPL_HANDSHAKE_RECV";
    case State::SuplPosinit: return "SUPL_POSINIT";
    case State::ESTABLISHED: return "ESTABLISHED";
    case State::MESSAGE: return "MESSAGE";
    case State::ERROR: return "ERROR";
    case State::EXIT: return "EXIT";
    }
    CORE_UNREACHABLE();
}

void Session::connect(std::string const& host, uint16_t port, std::string const& interface,
                      supl::TlsConfig const& tls) {
    VSCOPE_FUNCTIONF("\"%s\", %d, \"%s\"", host.c_str(), port, interface.c_str());

    if (mState != State::UNKNOWN && mState != State::EXIT) {
        ERRORF("invalid state: %s", state_to_string(mState));
        return;
    }

    mConnectionHost      = host;
    mConnectionPort      = port;
    mConnectionInterface = interface;
    mConnectionTls       = tls;
    switch_state(State::CONNECT);
}

void Session::switch_state(State state) {
    VSCOPE_FUNCTIONF("%s -> %s", state_to_string(mState), state_to_string(state));
    mState = state;
}

void Session::process() {
    for (;;) {
        VSCOPE_FUNCTIONF("%s", state_to_string(mState));

        if (mState == State::EXIT) {
            ASSERT(mScheduler, "scheduler not set");
            mScheduler->defer([this](scheduler::Scheduler& scheduler) {
                mTask.update(scheduler, -1, false, false, false);
            });
            return;
        }

        auto      state_start = std::chrono::steady_clock::now();
        NextState result{};
        switch (mState) {
        case State::UNKNOWN: result = state_unknown(); break;
        case State::CONNECT: result = state_connect(); break;
        case State::CONNECTING: result = state_connecting(); break;
        case State::ConnectionFailed: result = state_connection_failed(); break;
        case State::CONNECTED: result = state_connected(); break;
        case State::DISCONNECTED: result = state_disconnected(); break;
        case State::ERROR: result = state_error(); break;
        case State::SuplHandshakeSend: result = state_handshake_send(); break;
        case State::SuplHandshakeRecv: result = state_handshake_recv(); break;
        case State::SuplPosinit: result = state_posinit(); break;
        case State::ESTABLISHED: result = state_established(); break;
        case State::MESSAGE: result = state_message(); break;
        case State::EXIT: UNREACHABLE();
        }
        auto state_end = std::chrono::steady_clock::now();
        auto state_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(state_end - state_start).count();
        VERBOSEF("state %s took %lld ms", state_to_string(mState), state_ms);

        if (!result.schedule) {
            VERBOSEF("next: state: %s", state_to_string(result.next_state));
            switch_state(result.next_state);
        } else {
            VERBOSEF("next: read: %s, write: %s, error: %s", state_to_string(result.read_state),
                     state_to_string(result.write_state), state_to_string(result.error_state));
            if (!mSession || !mScheduler || mSession->fd() < 0 || mSession->is_disconnected()) {
                ERRORF("invalid supl session");
                switch_state(State::DISCONNECTED);
                return;
            }

            mNextReadState  = result.read_state;
            mNextWriteState = result.write_state;
            mNextErrorState = result.error_state;

            auto fd             = mSession->fd();
            auto wait_for_read  = result.read_state != State::UNKNOWN;
            auto wait_for_write = result.write_state != State::UNKNOWN;
            auto wait_for_error = result.error_state != State::UNKNOWN;
            mScheduler->defer([this, fd, wait_for_read, wait_for_write,
                               wait_for_error](scheduler::Scheduler& scheduler) {
                mTask.update(scheduler, fd, wait_for_read, wait_for_write, wait_for_error);
            });
            return;
        }
    }
}

void Session::process_read() {
    VSCOPE_FUNCTION();
    switch_state(mNextReadState);
    process();
}

void Session::process_write() {
    VSCOPE_FUNCTION();
    switch_state(mNextWriteState);
    process();
}

void Session::process_error() {
    VSCOPE_FUNCTION();
    switch_state(mNextErrorState);
    process();
}

NextState Session::state_unknown() {
    VSCOPE_FUNCTION();
    UNREACHABLE();
    return NextState::make().next(State::DISCONNECTED);
}

NextState Session::state_connect() {
    VSCOPE_FUNCTION();

    if (mSession) {
        return NextState::make().next(State::DISCONNECTED);
    }

    mSession = new supl::Session(supl::VERSION_2_1, mIdentity);
    if (on_supl_pdu) {
        mSession->on_ulp_pdu = [this](supl::Session::Direction direction, ULP_PDU const& pdu) {
            if (on_supl_pdu) on_supl_pdu(*this, direction == supl::Session::Direction::Sent, pdu);
        };
    }
    if (!mSession->connect(mConnectionHost, mConnectionPort, mConnectionInterface,
                           mConnectionTls)) {
        ERRORF("failed to connect to %s:%d (%s)", mConnectionHost.c_str(), mConnectionPort,
               mConnectionInterface.c_str());
        return NextState::make().next(State::DISCONNECTED);
    }

    return NextState::make().read(State::CONNECTING).write(State::CONNECTING).error(State::ERROR);
}

NextState Session::state_connecting() {
    VSCOPE_FUNCTION();

    auto r = mSession->handle_connection();
    switch (r) {
    case supl::Session::ConnectProgress::Done: return NextState::make().next(State::CONNECTED);
    case supl::Session::ConnectProgress::WantRead:
        return NextState::make().read(State::CONNECTING).error(State::ERROR);
    case supl::Session::ConnectProgress::WantWrite:
        return NextState::make().write(State::CONNECTING).error(State::ERROR);
    case supl::Session::ConnectProgress::Failed:
    default:
        ERRORF("failed to establish connection to %s:%d", mConnectionHost.c_str(), mConnectionPort);
        return NextState::make().next(State::ConnectionFailed);
    }
}

NextState Session::state_connection_failed() {
    VSCOPE_FUNCTION();
    return NextState::make().next(State::DISCONNECTED);
}

NextState Session::state_disconnected() {
    VSCOPE_FUNCTION();

    if (on_disconnected) {
        on_disconnected(*this);
    }

    return NextState::make().next(State::EXIT);
}

NextState Session::state_error() {
    VSCOPE_FUNCTION();
    return NextState::make().next(State::DISCONNECTED);
}

NextState Session::state_connected() {
    VSCOPE_FUNCTION();
    return NextState::make().next(State::SuplHandshakeSend);
}

NextState Session::state_handshake_send() {
    VSCOPE_FUNCTION();
    ASSERT(mSession != nullptr, "session is null");

    // TODO: Create a SETCapabilities object with all the capabilities in the Session
    supl::SETCapabilities capabilities{};
    capabilities.pos_technology                           = {};
    capabilities.pos_technology.agps_set_assisted         = true;
    capabilities.pos_technology.agps_set_based            = true;
    capabilities.pos_technology.autonomous_gps            = true;
    capabilities.pref_method                              = supl::PrefMethod::AgpsSETBasedPreferred;
    capabilities.pos_protocol.lpp.enabled                 = true;
    capabilities.pos_protocol.lpp.major_version_field     = mVersion.major;
    capabilities.pos_protocol.lpp.technical_version_field = mVersion.technical;
    capabilities.pos_protocol.lpp.editorial_version_field = mVersion.editorial;

    supl::START start{};
    start.set_capabilities        = capabilities;
    start.application_id.name     = "SUPL-3GPP-LPP-Client";
    start.application_id.provider = "Ericsson";
    start.application_id.version  = CLIENT_VERSION;
    start.location_id.cell        = mInitialCell;
    start.qop_horacc              = mHoracc.get();

    if (!mSession->handshake(start)) {
        ERRORF("failed to establish SUPL handshake");
        return NextState::make().next(State::DISCONNECTED);
    }

    return NextState::make().read(State::SuplHandshakeRecv).error(State::DISCONNECTED);
}

NextState Session::state_handshake_recv() {
    VSCOPE_FUNCTION();
    ASSERT(mSession != nullptr, "session is null");

    auto result = mSession->handle_handshake();
    if (result == supl::Session::Handshake::NoData) {
        return NextState::make().read(State::SuplHandshakeRecv).error(State::DISCONNECTED);
    } else if (result == supl::Session::Handshake::ERROR) {
        return NextState::make().error(State::DISCONNECTED);
    }

    return NextState::make().next(State::SuplPosinit);
}

NextState Session::state_posinit() {
    VSCOPE_FUNCTION();
    ASSERT(mSession != nullptr, "session is null");

    supl::SETCapabilities capabilities{};
    capabilities.pos_technology                           = {};
    capabilities.pos_technology.agps_set_assisted         = true;
    capabilities.pos_technology.agps_set_based            = true;
    capabilities.pos_technology.autonomous_gps            = true;
    capabilities.pref_method                              = supl::PrefMethod::AgpsSETBasedPreferred;
    capabilities.pos_protocol.lpp.enabled                 = true;
    capabilities.pos_protocol.lpp.major_version_field     = mVersion.major;
    capabilities.pos_protocol.lpp.technical_version_field = mVersion.technical;
    capabilities.pos_protocol.lpp.editorial_version_field = mVersion.editorial;

    supl::POSINIT posinit{};
    posinit.set_capabilities = capabilities;
    posinit.location_id.cell = mInitialCell;

    // TODO: We probably need to make sure that we don't send more payloads than what is allowed
    for (auto& pos : mPosQueue) {
        // move pos.payloads to posinit.payloads
        posinit.payloads.insert(posinit.payloads.end(),
                                std::make_move_iterator(pos.payloads.begin()),
                                std::make_move_iterator(pos.payloads.end()));
    }
    mPosQueue.clear();

    if (!mSession->send(posinit)) {
        ERRORF("failed to send SUPL POSINIT");
        return NextState::make().next(State::DISCONNECTED);
    }

    return NextState::make().next(State::ESTABLISHED);
}

NextState Session::state_established() {
    VSCOPE_FUNCTION();

    if (on_established) {
        on_established(*this);
    }

    return NextState::make().read(State::MESSAGE).error(State::DISCONNECTED);
}

NextState Session::state_message() {
    VSCOPE_FUNCTION();
    ASSERT(mSession != nullptr, "session is null");

    if (!mPosQueue.empty()) {
        DEBUGF("pos queue not empty");
        // TODO: Send SUPL POS for queued messages
    }

    if (!mSession->fill_receive_buffer()) {
        return NextState::make().next(State::DISCONNECTED);
    }

    for (;;) {
        supl::END end{};
        supl::POS pos{};
        auto      received = mSession->try_receive(nullptr, &end, &pos);
        if (received == supl::Session::Received::NoData) {
            return NextState::make().read(State::MESSAGE).error(State::DISCONNECTED);
        } else if (received == supl::Session::Received::END) {
            return NextState::make().next(State::DISCONNECTED);
        } else if (received == supl::Session::Received::POS) {
            process_supl_pos(pos);
            continue;
        } else if (received == supl::Session::Received::SessionTerminated ||
                   received == supl::Session::Received::InvalidSession) {
            return NextState::make().next(State::DISCONNECTED);
        } else {
            WARNF("problem receiving SUPL message");
            continue;
        }
    }
}

void Session::schedule(scheduler::Scheduler* scheduler) {
    VSCOPE_FUNCTION();
    ASSERT(scheduler != nullptr, "scheduler is null");

    mScheduler = scheduler;
    process();
}

void Session::cancel() {
    VSCOPE_FUNCTION();
    ASSERT(mScheduler != nullptr, "scheduler is null");

    switch_state(State::EXIT);

    if (mTask.is_scheduled()) {
        mTask.cancel();
    }

    if (mSession) {
        delete mSession;
        mSession = nullptr;
    }

    mScheduler = nullptr;
}

TransactionHandle Session::create_transaction(bool single_side_endable) {
    VSCOPE_FUNCTION();

    auto transaction = allocate_transaction();
    if (!transaction.is_valid()) {
        ERRORF("failed to allocate transaction id");
        return TransactionHandle::invalid();
    }

    if (!add_transaction(transaction, single_side_endable)) {
        ERRORF("failed to add transaction");
        return TransactionHandle::invalid();
    }

    return transaction;
}

void Session::delete_transaction(TransactionHandle const& transaction) {
    VSCOPE_FUNCTION();
    client_end_transaction(transaction);
}

bool Session::add_transaction(TransactionHandle const& transaction, bool single_side_endable) {
    VSCOPE_FUNCTIONF("%s,sse=%s", transaction.to_string().c_str(),
                     single_side_endable ? "true" : "false");

    if (transaction.id() < 0 || transaction.id() > 255) {
        ERRORF("invalid transaction id");
        return false;
    }

    if (mTransactions.find(transaction) != mTransactions.end()) {
        ERRORF("transaction already exists");
        return false;
    }

    TransactionData data{};
    data.handle                 = transaction;
    data.client_should_send_end = false;
    data.client_has_sent_end    = false;
    data.server_has_sent_end    = false;
    data.single_side_endable    = single_side_endable;

    DEBUGF("new transaction %s", transaction.to_string().c_str());
    mTransacionLookup[transaction.lookup()] = transaction;
    mTransactions[transaction]              = data;

    if (on_begin_transaction) {
        on_begin_transaction(*this, transaction);
    }

    return true;
}

bool Session::remove_transaction(TransactionHandle const& transaction) {
    VSCOPE_FUNCTIONF("%s", transaction.to_string().c_str());

    auto it = mTransactions.find(transaction);
    if (it == mTransactions.end()) {
        ERRORF("transaction %s not found", transaction.to_string().c_str());
        return false;
    }

    auto ended_by_both    = it->second.client_has_sent_end && it->second.client_has_sent_end;
    auto ended_by_someone = it->second.client_has_sent_end || it->second.server_has_sent_end;
    if (ended_by_both || (it->second.single_side_endable && ended_by_someone)) {
        if (on_end_transaction) {
            on_end_transaction(*this, transaction);
        }

        DEBUGF("del transaction %s", transaction.to_string().c_str());
        mTransacionLookup.erase(transaction.lookup());
        mTransactions.erase(transaction);

        if (transaction.initiator() == Initiator::TargetDevice) {
            mClientTransactions.erase(transaction.id());
        }
        return true;
    }

    return false;
}

void Session::server_end_transaction(TransactionHandle const& transaction) {
    VSCOPE_FUNCTIONF("%s", transaction.to_string().c_str());

    auto it = mTransactions.find(transaction);
    if (it == mTransactions.end()) {
        ERRORF("transaction %s not found", transaction.to_string().c_str());
        return;
    }

    if (it->second.server_has_sent_end) {
        WARNF("server ending same transaction multiple times");
    }

    it->second.server_has_sent_end = true;
    if (it->second.single_side_endable) {
        if (on_server_end_transaction) {
            on_server_end_transaction(*this, transaction);
        }
    }

    remove_transaction(transaction);
}

void Session::client_end_transaction(TransactionHandle const& transaction) {
    VSCOPE_FUNCTIONF("%s", transaction.to_string().c_str());

    auto it = mTransactions.find(transaction);
    if (it == mTransactions.end()) {
        ERRORF("transaction %s not found", transaction.to_string().c_str());
        return;
    }

    if (it->second.client_has_sent_end) {
        WARNF("client ending same transaction multiple times");
    }

    it->second.client_has_sent_end = true;
    remove_transaction(transaction);
}

TransactionHandle Session::allocate_transaction() {
    VSCOPE_FUNCTION();

    auto generation_id = mGenerationId;
    for (long i = 0; i < 255; i++) {
        auto id = (mTransactionId + i) % 256;
        if (mClientTransactions.find(id) == mClientTransactions.end()) {
            mTransactionId = (id + 1) % 256;
            mGenerationId += 1;
            auto transaction = TransactionHandle{this, id, generation_id, Initiator::TargetDevice};
            DEBUGF("alloc transaction %s", transaction.to_string().c_str());
            return transaction;
        }
    }

    return TransactionHandle::invalid();
}

void Session::send(TransactionHandle const& handle, Message& message,
                   long const* fixed_sequence_number) {
    VSCOPE_FUNCTION();

    DEBUGF("send message %s", handle.to_string().c_str());
    XTRACEF(&LOGLET_MODULE_REF2(lpp, print), "send:\n%s",
            encode_lpp_message_trace(message).c_str());

    // Ensure that the message doesn't already have a transactionID set and that endTransaction
    // is false
    if (message->transactionID) {
        WARNF("'transactionID' already set");
        return;
    } else if (message->endTransaction) {
        WARNF("'endTransaction' already set");
        return;
    } else if (message->sequenceNumber) {
        WARNF("'sequenceNumber' already set");
        return;
    }

    auto transaction = find_transaction(handle);
    if (!transaction) {
        WARNF("transaction %s not found", handle.to_string().c_str());
        return;
    }

    if (transaction->client_has_sent_end) {
        WARNF("trying to send message using ended transaction %s", handle.to_string().c_str());
        return;
    }

    // Set the transactionID and endTransaction fields
    auto transaction_id =
        reinterpret_cast<LPP_TransactionID*>(calloc(1, sizeof(LPP_TransactionID)));
    if (!transaction_id) {
        ERRORF("out of memory, dropping LPP message");
        return;
    }
    transaction_id->initiator         = handle.initiator() == Initiator::TargetDevice ?
                                            Initiator_targetDevice :
                                            Initiator_locationServer;
    transaction_id->transactionNumber = handle.id();
    message->transactionID            = transaction_id;
    message->endTransaction           = transaction->client_should_send_end;
    if (!mDisableSequenceNumber) {
        message->sequenceNumber =
            reinterpret_cast<SequenceNumber_t*>(calloc(1, sizeof(SequenceNumber_t)));
        if (!message->sequenceNumber) {
            ERRORF("out of memory, dropping LPP message");
            return;
        }
        if (fixed_sequence_number) {
            *message->sequenceNumber = *fixed_sequence_number;
        } else {
            *message->sequenceNumber = (mSequenceNumber % 255);
            mSequenceNumber += 1;
        }
    }

    auto lpp_message = encode_lpp_message(message);
    if (lpp_message.size() <= 0) {
        ERRORF("failed to encode LPP message");
        return;
    }

    supl::Payload payload{};
    payload.type = supl::Payload::Type::LPP;
    payload.data = lpp_message;

    supl::POS pos{};
    pos.payloads.push_back(std::move(payload));

    if (!mSession) {
        DEBUGF("session is null, queueing SUPL POS");
        mPosQueue.push_back(std::move(pos));
        if (mPosQueue.size() > 16) {
            WARNF("too many queued SUPL POS");
            mPosQueue.clear();
        }
    } else if (!mSession->send(pos)) {
        ERRORF("failed to send SUPL POS");
        mSession->disconnect();
        return;
    }

    if (transaction->client_should_send_end) {
        transaction->client_should_send_end = false;
        client_end_transaction(handle);
    }
}

void Session::send_with_end(TransactionHandle const& handle, Message& message) {
    VSCOPE_FUNCTION();

    auto transaction = find_transaction(handle);
    if (!transaction) return;

    transaction->client_should_send_end = true;
    send(handle, message);
}

void Session::abort(TransactionHandle const& handle) {
    VSCOPE_FUNCTION();

    auto message = create_abort();
    send_with_end(handle, message);
}

void Session::process_supl_pos(supl::POS const& pos) {
    VSCOPE_FUNCTION();

    for (auto const& payload : pos.payloads) {
        switch (payload.type) {
        case supl::Payload::Type::LPP:
            DEBUGF("lpp payload: %d bytes", payload.data.size());
            process_lpp_payload(payload);
            break;
        case supl::Payload::Type::NOTHING:
        case supl::Payload::Type::TIA801:
        case supl::Payload::Type::RRC:
        case supl::Payload::Type::RRLP: WARNF("unsupport payload type"); break;
        }
    }
}

void Session::process_lpp_payload(supl::Payload const& payload) {
    VSCOPE_FUNCTION();
    ASSERT(mSession != nullptr, "session is null");
    ASSERT(payload.type == supl::Payload::Type::LPP, "invalid payload type");

    auto decode_start = std::chrono::steady_clock::now();
    auto message      = decode_lpp_message(payload.data.data(), payload.data.size());
    auto decode_end   = std::chrono::steady_clock::now();
    auto decode_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(decode_end - decode_start).count();

    if (decode_ms > 100) {
        WARNF("LPP decode took %lld ms (payload size: %zu bytes)", decode_ms, payload.data.size());
    } else {
        VERBOSEF("LPP decode took %lld ms (payload size: %zu bytes)", decode_ms,
                 payload.data.size());
    }

    if (on_lpp_payload) {
        on_lpp_payload(*this, payload.data.data(), payload.data.size(), message != nullptr);
    }

    if (!message) {
        WARNF("failed to decode LPP message");
        return;
    }

    XTRACEF(&LOGLET_MODULE_REF2(lpp, print), "recv:\n%s",
            encode_lpp_message_trace(message).c_str());

    if (!message->transactionID) {
        WARNF("missing transaction id");
        return;
    } else if (!message->lpp_MessageBody) {
        WARNF("missing message body");
        return;
    }

    auto server_ended_transaction = message->endTransaction;
    auto transaction_ptr          = find_transaction(*message->transactionID);
    if (!transaction_ptr) {
        if (message->transactionID->initiator == Initiator_targetDevice) {
            if (!mHackServerInitiatedPush) {
                WARNF("transaction not found: %ld", message->transactionID->transactionNumber);
                // TODO: Send a endTransaction message to the server
                return;
            }
            WARNF("HACK: server-initiated-push: treating targetDevice transaction as "
                  "locationServer: %ld",
                  message->transactionID->transactionNumber);
            auto id     = message->transactionID->transactionNumber;
            auto handle = TransactionHandle{this, id, 0, Initiator::LocationServer};
            DEBUGF("recv message %s (hack)", handle.to_string().c_str());
            if (on_message) {
                on_message(*this, handle, std::move(message));
            }
            return;
        } else {
            auto handle = TransactionHandle{this, message->transactionID->transactionNumber,
                                            mGenerationId, Initiator::LocationServer};
            mGenerationId += 1;

            // TODO(ewasjon): How should we handle server created transactions?
            add_transaction(handle, true);

            transaction_ptr = find_transaction(*message->transactionID);
            if (!transaction_ptr) {
                ERRORF("failed to add transaction");
                return;
            }
        }
    }

    auto& transaction = *transaction_ptr;
    auto  handle      = transaction.handle;
    DEBUGF("recv message %s", handle.to_string().c_str());
    if (on_message) {
        on_message(*this, handle, std::move(message));
    }

    // We cannot access 'transaction' here as it may have been delete by the on_message
    // callback.
    if (server_ended_transaction) {
        server_end_transaction(handle);
    }
}

TransactionData* Session::find_transaction(LPP_TransactionID const& transaction_id) {
    VSCOPE_FUNCTION();

    auto id        = transaction_id.transactionNumber;
    auto initiator = transaction_id.initiator == Initiator_targetDevice ? Initiator::TargetDevice :
                                                                          Initiator::LocationServer;
    auto lookup    = TransactionLookup{id, initiator};
    auto it        = mTransacionLookup.find(lookup);
    return it != mTransacionLookup.end() ? find_transaction(it->second) : nullptr;
}

TransactionData* Session::find_transaction(TransactionHandle const& handle) {
    VSCOPE_FUNCTION();

    auto it = mTransactions.find(handle);
    if (it == mTransactions.end()) {
        return nullptr;
    } else {
        return &it->second;
    }
}

Message Session::decode_lpp_message(uint8_t const* data, size_t size) {
    VSCOPE_FUNCTION();

    // NOTE: Increase default max stack size to handle large messages.
    // TODO(ewasjon): Is this correct?
    asn_codec_ctx_t stack_ctx{};
    stack_ctx.max_stack_size = 1024 * 1024 * 4;

    LPP_Message* message{};
    auto         result = uper_decode_complete(&stack_ctx, &asn_DEF_LPP_Message,
                                               reinterpret_cast<void**>(&message), data, size);
    if (result.code == RC_FAIL) {
        WARNF("failed to decode uper: %zd bytes consumed", result.consumed);
        ASN_STRUCT_FREE(asn_DEF_LPP_Message, message);
        return nullptr;
    } else if (result.code == RC_WMORE) {
        WARNF("failed to decode uper: need more data");
        ASN_STRUCT_FREE(asn_DEF_LPP_Message, message);
        return nullptr;
    } else {
        return Message{message};
    }
}

std::vector<uint8_t> Session::encode_lpp_message(Message const& message) {
    VSCOPE_FUNCTION();

#if 0
    xer_fprint(stdout, &asn_DEF_LPP_Message, message.get());
#endif

    std::vector<uint8_t> buffer;
    buffer.resize(1024 * 16);

    auto buffer_size = buffer.size();
    auto buffer_ptr  = reinterpret_cast<void*>(buffer.data());

    auto result = uper_encode_to_buffer(&asn_DEF_LPP_Message, nullptr, message.get(), buffer_ptr,
                                        buffer_size);
    if (result.encoded == -1) {
        WARNF("failed to encode uper: %s",
              result.failed_type ? result.failed_type->name : "<unknown>");
#ifndef ASN_DISABLE_XER_SUPPORT
        WARNF("result:\n%s", encode_lpp_message_xer(message).c_str());
#endif
        return {};
    }

    ASSERT(result.encoded >= 0, "invalid encoded size");
    auto pdu_len = static_cast<size_t>((result.encoded + 7) >> 3);
    buffer.resize(pdu_len);
    return buffer;
}

std::string Session::encode_lpp_message_xer(Message const& message) {
    VSCOPE_FUNCTION();

#ifndef ASN_DISABLE_XER_SUPPORT
    std::stringstream buffer;
    xer_encode(
        &asn_DEF_LPP_Message, message.get(), XER_F_BASIC,
        [](void const* text_buffer, size_t text_size, void* app_key) -> int {
            auto string_stream = static_cast<std::ostream*>(app_key);
            string_stream->write(static_cast<char const*>(text_buffer),
                                 static_cast<std::streamsize>(text_size));
            return 0;
        },
        &buffer);
    auto xer_message = buffer.str();
    return xer_message;
#else
    (void)message;
    return {};
#endif
}

std::string Session::encode_lpp_message_jer(Message const& message, bool pretty) {
    VSCOPE_FUNCTION();
    if (!message || !jer::supported()) return {};

    auto copy = redact_message(message, loglet::hide_identity(), loglet::hide_key_material());
    if (!copy) return {};
    return jer::encode(&asn_DEF_LPP_Message, copy.get(), pretty);
}

bool Session::jer_supported() {
    return jer::supported();
}

void Session::set_trace_format(TraceFormat format) {
    if (format == TraceFormat::Jer && !jer::supported()) {
        WARNF("JER support is disabled in this build, LPP trace log will use XER");
        format = TraceFormat::Xer;
    }
    gTraceFormat = format;
}

Session::TraceFormat Session::trace_format() {
    return gTraceFormat;
}

}  // namespace lpp
