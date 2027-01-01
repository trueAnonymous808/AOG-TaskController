#include "shared_bus.hpp"

#include "aow_link.h"
#include "logging_utils.hpp"

#include <boost/asio.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <utility>
#include <vector>

using boost::asio::ip::tcp;
using Clock = std::chrono::steady_clock;

/// The terminal's side: a server for the AOW link, on a thread of its own.
class SharedBus::Link : private aow::link::Bus
{
public:
	using WriteFrame = std::function<bool(const isobus::CANMessageFrame &)>;
	using IsValid = std::function<bool()>;

	Link(const std::string &name, std::uint16_t port, WriteFrame writeFrame, IsValid isValid) :
	  writeFrame(std::move(writeFrame)), isValid(std::move(isValid)), wantedPort(port), acceptor(io), listenTimer(io), workTimer(io), gateway("AOG-TaskController (" + name + ")", { make_channel(name) }, *this, [](const std::string &line) { log("Shared bus") << line << std::endl; })
	{
		listen();
		thread = std::thread([this]() { run(); });
	}

	~Link() override
	{
		boost::asio::post(io, [this]() {
			stopping = true;
			listenTimer.cancel();
			boost::system::error_code ignored;
			acceptor.close(ignored);
			gateway.shutdown();
			work();
		});
		thread.join();
	}

	std::uint16_t get_port() const
	{
		return listeningPort;
	}

	/// A frame that the adapter heard, for the terminal. Any thread, returns at once.
	void frame_from_bus(const isobus::CANMessageFrame &canFrame)
	{
		if (!wanted)
		{
			return;
		}
		const std::lock_guard<std::mutex> lock(forTerminalMutex);
		const auto now = Clock::now();
		const bool wasEmpty = forTerminal.empty();
		take_carried(now); // First the question, then the answer
		if (busFreeAt > now)
		{
			// What waits in the adapter had to let it pass; unless the driver kept it for long, and hands over many at once
			busFreeAt = std::max(busFreeAt, std::min(busFreeAt + time_on_bus(canFrame), now + LONGEST_AHEAD));
		}
		if (forTerminal.size() < MAX_FOR_TERMINAL)
		{
			forTerminal.push_back(canFrame);
		}
		else
		{
			lostFrames++;
		}
		if (wasEmpty)
		{
			boost::asio::post(io, [this]() { work(); });
		}
	}

	/// A frame of the task controller that the adapter took, for the terminal. Any thread, returns at once.
	/// The terminal gets it when the bus can have carried it, not before: otherwise nothing would slow down the upload
	/// of the task controller's own pages, and the commands for the sections would wait behind thousands of frames.
	void frame_to_bus(const isobus::CANMessageFrame &canFrame)
	{
		if (!wanted)
		{
			return;
		}
		const std::lock_guard<std::mutex> lock(forTerminalMutex);
		const auto due = occupy_bus(canFrame);
		if (underway.size() >= MAX_FOR_TERMINAL)
		{
			lostFrames++;
			return;
		}
		underway.emplace_back(due, canFrame);
		if (1 == underway.size())
		{
			boost::asio::post(io, [this]() { work(); });
		}
	}

private:
	/// One connection. It is kept until its last handler has run.
	struct Client
	{
		explicit Client(tcp::socket s) :
		  socket(std::move(s))
		{
		}

		tcp::socket socket;
		std::array<std::uint8_t, 1024> input; ///< At most 51 frames of 8 bytes, which get through in 60 of the 100 ms that they may wait
		std::string output; ///< What is being sent
		bool sending = false;
		bool waiting = false; ///< Nothing is read from it until the bus took what it sent
		std::string lastWords;
		bool leaving = false; ///< It gets its last words, and is closed when it has closed its end, or after a while
		Clock::time_point leaveUntil;
	};
	using ClientPtr = std::shared_ptr<Client>;

	static constexpr std::size_t MAX_FOR_TERMINAL = 2000; ///< About a second of a full bus
	static constexpr std::size_t MAX_UNSENT_BYTES = 64 * 1024; ///< Two seconds of a full bus. A terminal that is this far behind does not read
	static constexpr int SEND_BUFFER_BYTES = 32 * 1024; ///< The system would keep megabytes for it, and it would get them late
	static constexpr std::uint32_t BITRATE = 250000;
	static constexpr int TERMINAL_SHARE = 2; ///< One frame of the terminal, then room for one of the others: half of the bus
	static constexpr std::chrono::milliseconds TERMINAL_AHEAD = std::chrono::milliseconds(40); ///< So much it may send at once
	static constexpr std::chrono::milliseconds LONGEST_AHEAD = std::chrono::milliseconds(500); ///< More than one upload keeps waiting in the adapter

	/// How long a frame takes on the bus, with a tenth more for the bits that are stuffed in
	static std::chrono::nanoseconds time_on_bus(const isobus::CANMessageFrame &canFrame)
	{
		return std::chrono::nanoseconds(((canFrame.isExtendedFrame ? 67 : 47) + 8 * canFrame.dataLength) * (1100000000LL / BITRATE));
	}

	/// Counts a frame that the adapter took. The caller holds forTerminalMutex.
	/// @returns When the bus can have carried it, behind everything that waits in the adapter
	Clock::time_point occupy_bus(const isobus::CANMessageFrame &canFrame)
	{
		busFreeAt = std::max(busFreeAt, Clock::now()) + time_on_bus(canFrame);
		return busFreeAt;
	}

	/// Moves what the bus has carried by now to what the terminal gets. The caller holds forTerminalMutex.
	void take_carried(Clock::time_point now)
	{
		while (!underway.empty() && underway.front().first <= now)
		{
			forTerminal.push_back(underway.front().second);
			underway.pop_front();
		}
	}

	static std::uint64_t now_ms()
	{
		return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
	}

	static aow::link::Channel make_channel(const std::string &name)
	{
		aow::link::Channel channel;
		channel.name = name;
		channel.bitrate = BITRATE;
		return channel;
	}

	void run()
	{
		// An error of the link must never end the task controller
		while (true)
		{
			try
			{
				io.run();
				return;
			}
			catch (const std::exception &e)
			{
				log("Shared bus") << "Error: " << e.what() << std::endl;
			}
		}
	}

	void listen()
	{
		boost::system::error_code error;
		acceptor.open(tcp::v4(), error);
#if !defined(_WIN32)
		// On Windows this would let two programs have the same port; elsewhere it only allows a restart right away
		if (!error)
		{
			acceptor.set_option(tcp::acceptor::reuse_address(true), error);
		}
#endif
		if (!error)
		{
			acceptor.bind(tcp::endpoint(boost::asio::ip::address_v4::loopback(), wantedPort), error);
		}
		if (!error)
		{
			acceptor.listen(4, error);
		}
		if (error)
		{
			if (!listenErrorLogged)
			{
				listenErrorLogged = true;
				log("Shared bus") << "No terminal can connect to port " << wantedPort << " yet: " << error.message() << std::endl;
			}
			listen_later();
			return;
		}
		listeningPort = acceptor.local_endpoint(error).port();
		log("Shared bus") << "A terminal on this computer can connect to port " << listeningPort << std::endl;
		accept();
	}

	void listen_later()
	{
		boost::system::error_code ignored;
		acceptor.close(ignored);
		listenTimer.expires_after(std::chrono::seconds(2));
		listenTimer.async_wait([this](const boost::system::error_code &canceled) {
			if (!canceled && !stopping)
			{
				listen();
			}
		});
	}

	void accept()
	{
		acceptor.async_accept([this](const boost::system::error_code &error, tcp::socket socket) {
			if (stopping || !acceptor.is_open())
			{
				return;
			}
			if (error)
			{
				listen_later();
				return;
			}
			boost::system::error_code ignored;
			socket.set_option(tcp::no_delay(true), ignored);
			socket.set_option(boost::asio::socket_base::send_buffer_size(SEND_BUFFER_BYTES), ignored);
			const int id = nextId++;
			const auto client = std::make_shared<Client>(std::move(socket));
			clients[id] = client;
			wanted = true;
			gateway.accepted(id, "port " + std::to_string(client->socket.remote_endpoint(ignored).port()), now_ms());
			read(id, client);
			work();
			accept();
		});
	}

	void read(int id, const ClientPtr &client)
	{
		client->socket.async_read_some(boost::asio::buffer(client->input), [this, id, client](const boost::system::error_code &error, std::size_t length) {
			if (!client->socket.is_open())
			{
				return;
			}
			if (error)
			{
				gateway.lost(id, error.message());
				remove(id, client);
			}
			else
			{
				if (!client->leaving)
				{
					gateway.received(id, client->input.data(), length, now_ms());
				}
				work(); // First what it sent, so one that floods cannot fill the memory
				read_when_done(id, client);
				return;
			}
			work();
		});
	}

	/// Reads on once the bus took, or dropped, what the terminal has sent.
	void read_when_done(int id, const ClientPtr &client)
	{
		if (!client->socket.is_open())
		{
			return;
		}
		if (gateway.txPending())
		{
			client->waiting = true; // work() goes on with it
			return;
		}
		client->waiting = false;
		read(id, client);
	}

	void send(int id, const ClientPtr &client)
	{
		client->sending = true;
		boost::asio::async_write(client->socket, boost::asio::buffer(client->output), [this, id, client](const boost::system::error_code &error, std::size_t) {
			client->sending = false;
			client->output.clear();
			if (!client->socket.is_open())
			{
				return;
			}
			if (error)
			{
				gateway.lost(id, error.message());
				remove(id, client);
			}
			else if (client->leaving)
			{
				go_on_leaving(id, client);
			}
			work();
		});
	}

	/// Closes a connection; what was not sent yet is dropped, so nothing arrives late.
	void remove(int id, const ClientPtr &client)
	{
		boost::system::error_code ignored;
		client->socket.set_option(boost::asio::socket_base::linger(true, 0), ignored);
		client->socket.close(ignored);
		clients.erase(id);
	}

	/// Everything that is due. Runs after every event, and while there is a terminal at least every 10 ms.
	void work()
	{
		std::vector<isobus::CANMessageFrame> frames;
		{
			const std::lock_guard<std::mutex> lock(forTerminalMutex);
			take_carried(Clock::now());
			frames.swap(forTerminal);
		}
		aow::link::Channel channel;
		channel.bitrate = BITRATE;
		channel.state = isValid() ? aow::link::ErrorActive : aow::link::Down;
		channel.overflow = lostFrames;
		gateway.setChannel(0, channel);
		for (const isobus::CANMessageFrame &canFrame : frames)
		{
			gateway.fromBus(to_link(canFrame));
		}
		gateway.tick(now_ms());

		const auto now = Clock::now();
		for (const auto &[id, client] : std::map<int, ClientPtr>(clients))
		{
			std::string *output = gateway.output(id);
			if (nullptr != output && output->size() > MAX_UNSENT_BYTES)
			{
				gateway.lost(id, "it does not read");
			}
			else if (nullptr != output && !output->empty() && !client->sending)
			{
				client->output.swap(*output);
				send(id, client);
			}
			else if (client->leaving && now >= client->leaveUntil)
			{
				remove(id, client);
			}
			if (client->waiting)
			{
				read_when_done(id, client);
			}
		}
		for (auto &[id, lastWords] : gateway.takeClosing())
		{
			const auto it = clients.find(id);
			if (clients.end() != it)
			{
				say_goodbye(id, ClientPtr(it->second), lastWords);
			}
		}

		wanted = !clients.empty();
		if (wanted)
		{
			auto next = Clock::now() + std::chrono::milliseconds(gateway.txPending() ? 1 : 10);
			{
				const std::lock_guard<std::mutex> lock(forTerminalMutex);
				if (!underway.empty())
				{
					next = std::min(next, underway.front().first);
				}
			}
			workTimer.expires_at(next);
			workTimer.async_wait([this](const boost::system::error_code &canceled) {
				if (!canceled)
				{
					work();
				}
			});
		}
		else
		{
			workTimer.cancel();
		}
	}

	/// Tells it why, if there is a reason to tell. It is closed once it has closed its own end: closing right away
	/// would reset the connection, and Windows then throws away what the other side has not read yet.
	void say_goodbye(int id, const ClientPtr &client, const std::string &lastWords)
	{
		if (lastWords.empty())
		{
			remove(id, client);
			return;
		}
		client->leaving = true;
		client->leaveUntil = Clock::now() + std::chrono::milliseconds(300);
		client->lastWords = lastWords;
		if (!client->sending)
		{
			go_on_leaving(id, client);
		}
	}

	/// Nothing is being sent to it: now its last words, and then the end of this side.
	void go_on_leaving(int id, const ClientPtr &client)
	{
		if (!client->lastWords.empty())
		{
			client->output.swap(client->lastWords);
			send(id, client);
			return;
		}
		boost::system::error_code error;
		client->socket.shutdown(tcp::socket::shutdown_send, error);
		if (error)
		{
			remove(id, client);
		}
	}

	static aow::link::Frame to_link(const isobus::CANMessageFrame &canFrame)
	{
		aow::link::Frame frame;
		frame.extended = canFrame.isExtendedFrame;
		frame.id = canFrame.identifier;
		frame.timeUs = static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
		frame.len = std::min<std::uint8_t>(canFrame.dataLength, 8);
		std::memcpy(frame.data, canFrame.data, frame.len);
		return frame;
	}

	// The gateway hands over a frame of the terminal, and tries it again for a tenth of a second while it is "Full"
	Write write(const aow::link::Frame &frame) override
	{
		const auto now = Clock::now();
		if (terminalFreeAt > now + TERMINAL_AHEAD)
		{
			return Write::Full; // It never gets the whole bus, whatever goes wrong in it
		}
		isobus::CANMessageFrame canFrame = {};
		canFrame.isExtendedFrame = frame.extended;
		canFrame.identifier = frame.id;
		canFrame.dataLength = frame.len;
		std::memcpy(canFrame.data, frame.data, frame.len);
		if (!writeFrame(canFrame))
		{
			return Write::Full;
		}
		terminalFreeAt = std::max(terminalFreeAt, now) + TERMINAL_SHARE * time_on_bus(canFrame);
		const std::lock_guard<std::mutex> lock(forTerminalMutex);
		occupy_bus(canFrame);
		return Write::Sent;
	}

	void drain(std::uint8_t) override
	{
		const std::lock_guard<std::mutex> lock(forTerminalMutex);
		forTerminal.clear();
		underway.clear();
	}

	const WriteFrame writeFrame;
	const IsValid isValid;
	const std::uint16_t wantedPort;
	std::atomic<std::uint16_t> listeningPort = { 0 };
	std::atomic_bool wanted = { false }; ///< Somebody is connected
	std::atomic<std::uint32_t> lostFrames = { 0 };

	std::mutex forTerminalMutex;
	std::vector<isobus::CANMessageFrame> forTerminal; ///< What was on the bus
	std::deque<std::pair<Clock::time_point, isobus::CANMessageFrame>> underway; ///< What the adapter took, and when the bus can have carried it
	Clock::time_point busFreeAt; ///< When the bus can have carried everything that the adapter took

	// The rest belongs to the link's thread
	boost::asio::io_context io;
	tcp::acceptor acceptor;
	boost::asio::steady_timer listenTimer;
	boost::asio::steady_timer workTimer;
	aow::link::Gateway gateway;
	std::map<int, ClientPtr> clients;
	Clock::time_point terminalFreeAt; ///< When the terminal has used up its share
	int nextId = 1;
	bool listenErrorLogged = false;
	bool stopping = false;
	std::thread thread;
};

SharedBus::SharedBus(std::shared_ptr<isobus::CANHardwarePlugin> adapter, std::uint16_t port) :
  adapter(std::move(adapter)), port(port)
{
}

SharedBus::~SharedBus()
{
	close();
}

std::string SharedBus::get_name() const
{
	return adapter->get_name();
}

bool SharedBus::get_is_valid() const
{
	return adapter->get_is_valid();
}

std::string SharedBus::get_last_error() const
{
	return adapter->get_last_error();
}

std::uint16_t SharedBus::get_port() const
{
	return link ? link->get_port() : 0;
}

std::shared_ptr<isobus::CANHardwarePlugin> SharedBus::real_adapter(const std::shared_ptr<isobus::CANHardwarePlugin> &canDriver)
{
	const auto sharedBus = std::dynamic_pointer_cast<SharedBus>(canDriver);
	return sharedBus ? sharedBus->adapter : canDriver;
}

void SharedBus::open()
{
	if (running)
	{
		if (adapter->get_is_valid())
		{
			return;
		}
		close(); // It was lost, and is opened once more
	}
	opened = true;
	adapter->open();
	if (!adapter->get_is_valid())
	{
		return;
	}
	try
	{
		link = std::make_unique<Link>(
		  adapter->get_name(), port, [this](const isobus::CANMessageFrame &canFrame) { return write_from_terminal(canFrame); }, [this]() { return adapter->get_is_valid(); });
	}
	catch (const std::exception &e)
	{
		log("Shared bus") << "No terminal can use the adapter: " << e.what() << std::endl;
	}
	running = true;
	reader = std::thread([this]() { read_adapter(); });
}

void SharedBus::close()
{
	{
		const std::lock_guard<std::mutex> lock(receivedMutex);
		running = false;
	}
	receivedChanged.notify_all();
	if (reader.joinable())
	{
		reader.join();
	}
	link.reset();
	{
		const std::lock_guard<std::mutex> lock(receivedMutex);
		received.clear();
	}
	if (opened)
	{
		opened = false; // Not every driver can be closed twice
		adapter->close();
	}
}

bool SharedBus::read_frame(isobus::CANMessageFrame &canFrame)
{
	std::unique_lock<std::mutex> lock(receivedMutex);
	if (!receivedChanged.wait_for(lock, std::chrono::milliseconds(100), [this]() { return !received.empty() || !running; }) || received.empty())
	{
		return false;
	}
	canFrame = received.front();
	received.pop_front();
	if (MAX_RECEIVED - 1 == received.size())
	{
		receivedChanged.notify_all(); // The adapter's thread waited for room
	}
	return true;
}

bool SharedBus::write_frame(const isobus::CANMessageFrame &canFrame)
{
	if (!running || !write_to_adapter(canFrame))
	{
		return false;
	}
	if (link)
	{
		link->frame_to_bus(canFrame);
	}
	return true;
}

bool SharedBus::write_to_adapter(const isobus::CANMessageFrame &canFrame)
{
	const std::lock_guard<std::mutex> lock(writeMutex);
	return adapter->get_is_valid() && adapter->write_frame(canFrame);
}

bool SharedBus::write_from_terminal(const isobus::CANMessageFrame &canFrame)
{
	{
		const std::lock_guard<std::mutex> lock(receivedMutex);
		if (received.size() >= MAX_RECEIVED)
		{
			return false;
		}
	}
	if (!write_to_adapter(canFrame))
	{
		return false;
	}
	{
		const std::lock_guard<std::mutex> lock(receivedMutex);
		received.push_back(canFrame);
	}
	receivedChanged.notify_all();
	return true;
}

void SharedBus::read_adapter()
{
	while (running)
	{
		if (!adapter->get_is_valid())
		{
			// As the stack does: look again in a second. What was read before is no news by then.
			std::unique_lock<std::mutex> lock(receivedMutex);
			received.clear();
			receivedChanged.wait_for(lock, std::chrono::seconds(1), [this]() { return !running; });
			continue;
		}
		isobus::CANMessageFrame canFrame = {};
		if (!adapter->read_frame(canFrame))
		{
			std::this_thread::yield();
			continue;
		}
		if (link)
		{
			link->frame_from_bus(canFrame);
		}
		{
			std::unique_lock<std::mutex> lock(receivedMutex);
			receivedChanged.wait(lock, [this]() { return received.size() < MAX_RECEIVED || !running; });
			received.push_back(canFrame);
		}
		receivedChanged.notify_all();
	}
}
