// The adapter shared with a terminal: a made-up adapter on one side, a terminal's end of the link on the other.

#include "shared_bus.hpp"

#include "aow_link.h"

#include <gtest/gtest.h>
#include <boost/asio.hpp>

#include <chrono>
#include <cstring>
#include <functional>
#include <vector>

using namespace std::chrono_literals;
using boost::asio::ip::tcp;
using Clock = std::chrono::steady_clock;

namespace
{
	isobus::CANMessageFrame numbered(std::uint32_t identifier, std::uint32_t number)
	{
		isobus::CANMessageFrame frame = {};
		frame.identifier = identifier;
		frame.isExtendedFrame = true;
		frame.dataLength = 8;
		std::memcpy(frame.data, &number, sizeof(number));
		return frame;
	}

	std::uint32_t number_of(const std::uint8_t *data)
	{
		std::uint32_t number = 0;
		std::memcpy(&number, data, sizeof(number));
		return number;
	}

	bool within(std::chrono::milliseconds time, const std::function<bool()> &done)
	{
		const auto end = Clock::now() + time;
		while (!done())
		{
			if (Clock::now() > end)
			{
				return false;
			}
			std::this_thread::sleep_for(1ms);
		}
		return true;
	}

	/// An adapter that hears what the test says, and never itself, like the real ones.
	class MadeUpAdapter : public isobus::CANHardwarePlugin
	{
	public:
		std::string get_name() const override
		{
			return "Made up";
		}
		bool get_is_valid() const override
		{
			return valid;
		}
		void open() override
		{
			valid = opens.load();
			opened++;
		}
		void close() override
		{
			valid = false;
			closed++;
		}
		bool read_frame(isobus::CANMessageFrame &frame) override
		{
			// Reads for a long time, as some of the real ones do
			std::unique_lock<std::mutex> lock(mutex);
			if (!changed.wait_for(lock, 100ms, [this]() { return !bus.empty(); }))
			{
				return false;
			}
			frame = bus.front();
			bus.pop_front();
			return true;
		}
		bool write_frame(const isobus::CANMessageFrame &frame) override
		{
			const std::lock_guard<std::mutex> lock(mutex);
			EXPECT_FALSE(writing.exchange(true)) << "two threads write at once";
			if (takes)
			{
				written.push_back(frame);
			}
			writing = false;
			return takes;
		}
		std::string get_last_error() const override
		{
			return "made up as well";
		}
		void hear(const isobus::CANMessageFrame &frame)
		{
			const std::lock_guard<std::mutex> lock(mutex);
			bus.push_back(frame);
			changed.notify_all();
		}
		std::vector<isobus::CANMessageFrame> get_written()
		{
			const std::lock_guard<std::mutex> lock(mutex);
			return written;
		}

		std::atomic_bool opens = { true };
		std::atomic_bool valid = { false };
		std::atomic_bool takes = { true };
		std::atomic_int opened = { 0 };
		std::atomic_int closed = { 0 };

	private:
		std::mutex mutex;
		std::condition_variable changed;
		std::deque<isobus::CANMessageFrame> bus;
		std::vector<isobus::CANMessageFrame> written;
		std::atomic_bool writing = { false };
	};

	/// A terminal's end of the link. It says that it is there every 100 ms, unless told not to.
	class Terminal
	{
	public:
		explicit Terminal(std::uint16_t port, const std::string &name = "trial", bool speaks = true, bool reads = true) :
		  socket(io), speaks(speaks)
		{
			socket.open(tcp::v4());
			if (!reads)
			{
				socket.set_option(boost::asio::socket_base::receive_buffer_size(4096)); // It is full soon
			}
			socket.connect(tcp::endpoint(boost::asio::ip::address_v4::loopback(), port));
			std::string body(aow::link::kMagic, 4);
			body += static_cast<char>(aow::link::kVersion);
			body += static_cast<char>(aow::link::Control);
			aow::link::putStr(body, name);
			std::string hello;
			aow::link::putMessage(hello, aow::link::Hello, body);
			write(hello);
			if (reads)
			{
				start_reading();
			}
			beater = std::thread([this]() { beat(); });
		}

		~Terminal()
		{
			running = false;
			boost::system::error_code ignored;
			socket.shutdown(tcp::socket::shutdown_both, ignored);
			if (reader.joinable())
			{
				reader.join();
			}
			beater.join();
		}

		void start_reading()
		{
			reader = std::thread([this]() { read(); });
		}

		bool is_linked()
		{
			const std::lock_guard<std::mutex> lock(mutex);
			return linked && !closed;
		}

		bool is_closed()
		{
			const std::lock_guard<std::mutex> lock(mutex);
			return closed;
		}

		void send(const isobus::CANMessageFrame &frame)
		{
			aow::link::Frame f;
			f.extended = frame.isExtendedFrame;
			f.id = frame.identifier;
			f.len = frame.dataLength;
			std::memcpy(f.data, frame.data, f.len);
			std::string message;
			aow::link::putFrame(message, f);
			write(message);
		}

		std::vector<aow::link::Frame> get_frames()
		{
			const std::lock_guard<std::mutex> lock(mutex);
			return frames;
		}

		int get_state()
		{
			const std::lock_guard<std::mutex> lock(mutex);
			return state;
		}

		int get_reason()
		{
			const std::lock_guard<std::mutex> lock(mutex);
			return reason;
		}

		std::string get_last_words()
		{
			const std::lock_guard<std::mutex> lock(mutex);
			return lastWords;
		}

		std::string get_gateway()
		{
			const std::lock_guard<std::mutex> lock(mutex);
			return gateway;
		}

	private:
		void write(const std::string &message)
		{
			const std::lock_guard<std::mutex> lock(writeMutex);
			boost::system::error_code ignored;
			boost::asio::write(socket, boost::asio::buffer(message), ignored);
		}

		void beat()
		{
			while (running)
			{
				if (speaks)
				{
					std::string message;
					aow::link::putHeartbeat(message, 1, 0, 0);
					write(message);
				}
				std::this_thread::sleep_for(100ms);
			}
		}

		void read()
		{
			boost::system::error_code error;
			while (true)
			{
				std::uint8_t head[2];
				std::uint8_t body[256];
				boost::asio::read(socket, boost::asio::buffer(head), error);
				if (!error)
				{
					boost::asio::read(socket, boost::asio::buffer(body, head[1]), error);
				}
				const std::lock_guard<std::mutex> lock(mutex);
				if (error)
				{
					closed = true;
					return;
				}
				if (aow::link::Hello == head[0])
				{
					linked = true;
					gateway.assign(reinterpret_cast<const char *>(body) + 7, body[6]);
				}
				else if (aow::link::FrameMsg == head[0])
				{
					aow::link::Frame frame;
					frame.extended = body[1] & 1;
					std::memcpy(&frame.id, body + 2, 4);
					frame.len = static_cast<std::uint8_t>(head[1] - 10);
					std::memcpy(frame.data, body + 10, frame.len);
					frames.push_back(frame);
				}
				else if (aow::link::Status == head[0])
				{
					state = body[1];
				}
				else if (aow::link::Close == head[0])
				{
					reason = body[0];
					lastWords.assign(reinterpret_cast<const char *>(body) + 2, body[1]);
				}
			}
		}

		boost::asio::io_context io;
		tcp::socket socket;
		const bool speaks;
		std::atomic_bool running = { true };
		std::mutex writeMutex;
		std::mutex mutex;
		std::vector<aow::link::Frame> frames;
		std::string lastWords, gateway;
		int state = -1, reason = -1;
		bool linked = false, closed = false;
		std::thread reader, beater;
	};

	class SharedBusTest : public testing::Test
	{
	protected:
		void SetUp() override
		{
			bus.open();
			ASSERT_TRUE(bus.get_is_valid());
			ASSERT_NE(0, bus.get_port());
		}

		void TearDown() override
		{
			bus.close();
		}

		bool read(isobus::CANMessageFrame &frame, std::chrono::milliseconds time = 1000ms)
		{
			return within(time, [&]() { return bus.read_frame(frame); });
		}

		static void link(Terminal &terminal)
		{
			ASSERT_TRUE(within(1000ms, [&]() { return terminal.is_linked(); }));
		}

		std::shared_ptr<MadeUpAdapter> adapter = std::make_shared<MadeUpAdapter>();
		SharedBus bus{ adapter, 0 };
	};
}

TEST_F(SharedBusTest, WithoutATerminalItIsTheAdapter)
{
	EXPECT_EQ("Made up", bus.get_name());
	EXPECT_EQ("made up as well", bus.get_last_error());
	adapter->hear(numbered(0x18FF0080, 1));
	isobus::CANMessageFrame frame = {};
	ASSERT_TRUE(read(frame));
	EXPECT_EQ(0x18FF0080u, frame.identifier);
	EXPECT_TRUE(frame.isExtendedFrame);
	EXPECT_EQ(8, frame.dataLength);
	EXPECT_EQ(1u, number_of(frame.data));
	EXPECT_TRUE(bus.write_frame(numbered(0x18FF00F7, 2)));
	EXPECT_EQ(1u, adapter->get_written().size());
	adapter->takes = false;
	EXPECT_FALSE(bus.write_frame(numbered(0x18FF00F7, 3)));
	EXPECT_FALSE(bus.read_frame(frame)) << "it hears itself";
	adapter->valid = false;
	EXPECT_FALSE(bus.get_is_valid());
}

TEST_F(SharedBusTest, WhatTheAdapterHearsReachesBoth)
{
	Terminal terminal(bus.get_port());
	link(terminal);
	EXPECT_EQ("AOG-TaskController (Made up)", terminal.get_gateway());
	adapter->hear(numbered(0x18FF0080, 7));
	isobus::CANMessageFrame frame = {};
	ASSERT_TRUE(read(frame));
	EXPECT_EQ(7u, number_of(frame.data));
	ASSERT_TRUE(within(1000ms, [&]() { return 1 == terminal.get_frames().size(); }));
	EXPECT_EQ(0x18FF0080u, terminal.get_frames()[0].id);
	EXPECT_TRUE(terminal.get_frames()[0].extended);
	EXPECT_EQ(7u, number_of(terminal.get_frames()[0].data));
}

TEST_F(SharedBusTest, TheTerminalHearsTheTaskController)
{
	Terminal terminal(bus.get_port());
	link(terminal);
	adapter->takes = false;
	EXPECT_FALSE(bus.write_frame(numbered(0x18FF00F7, 1)));
	adapter->takes = true;
	EXPECT_TRUE(bus.write_frame(numbered(0x18FF00F7, 2)));
	ASSERT_TRUE(within(1000ms, [&]() { return !terminal.get_frames().empty(); }));
	std::this_thread::sleep_for(50ms);
	ASSERT_EQ(1u, terminal.get_frames().size()) << "a frame that never was on the bus";
	EXPECT_EQ(2u, number_of(terminal.get_frames()[0].data));
}

TEST_F(SharedBusTest, TheTaskControllerHearsTheTerminalAtOnce)
{
	Terminal terminal(bus.get_port());
	link(terminal);
	isobus::CANMessageFrame frame = {};
	for (std::uint32_t i = 0; i < 20; i++)
	{
		const auto sent = Clock::now();
		terminal.send(numbered(0x18FF0026, i));
		ASSERT_TRUE(read(frame));
		// The adapter's reading waits 100 ms on a quiet bus; this must not
		EXPECT_LT(Clock::now() - sent, 60ms);
		EXPECT_EQ(0x18FF0026u, frame.identifier);
		EXPECT_EQ(i, number_of(frame.data));
	}
	EXPECT_EQ(20u, adapter->get_written().size());
	std::this_thread::sleep_for(50ms);
	EXPECT_TRUE(terminal.get_frames().empty()) << "it hears itself";
}

TEST_F(SharedBusTest, NothingIsLostOrChangesPlaces)
{
	// Three times 600 a second: nearly all that the bus carries. Late ones catch up, as the shortest rest on Windows is 15 ms
	static constexpr std::uint32_t MANY = 1200;
	const auto start = Clock::now();
	const auto wait_for_turn = [start](std::uint32_t i) { std::this_thread::sleep_until(start + i * 1667us); };
	Terminal terminal(bus.get_port());
	link(terminal);
	std::thread implement([this, wait_for_turn]() {
		for (std::uint32_t i = 0; i < MANY; i++)
		{
			wait_for_turn(i);
			adapter->hear(numbered(0x18FF0080, i));
		}
	});
	std::thread taskController([this, wait_for_turn]() {
		for (std::uint32_t i = 0; i < MANY; i++)
		{
			wait_for_turn(i);
			EXPECT_TRUE(bus.write_frame(numbered(0x18FF00F7, i)));
		}
	});
	std::thread operating([&terminal, wait_for_turn]() {
		for (std::uint32_t i = 0; i < MANY; i++)
		{
			wait_for_turn(i);
			terminal.send(numbered(0x18FF0026, i));
		}
	});
	std::uint32_t fromImplement = 0, fromTerminal = 0;
	const auto end = Clock::now() + 20s;
	while (fromImplement + fromTerminal < 2 * MANY && Clock::now() < end)
	{
		isobus::CANMessageFrame frame = {};
		if (bus.read_frame(frame))
		{
			std::uint32_t &expected = 0x18FF0080 == frame.identifier ? fromImplement : fromTerminal;
			ASSERT_EQ(expected, number_of(frame.data));
			expected++;
		}
	}
	implement.join();
	taskController.join();
	operating.join();
	EXPECT_EQ(MANY, fromImplement);
	EXPECT_EQ(MANY, fromTerminal);
	EXPECT_TRUE(within(3000ms, [&]() { return 2 * MANY == terminal.get_frames().size(); })) << terminal.get_frames().size();
	fromImplement = 0;
	std::uint32_t fromTaskController = 0;
	for (const auto &frame : terminal.get_frames())
	{
		std::uint32_t &expected = 0x18FF0080 == frame.id ? fromImplement : fromTaskController;
		ASSERT_EQ(expected, number_of(frame.data));
		expected++;
	}
	EXPECT_EQ(2 * MANY, adapter->get_written().size());
}

TEST_F(SharedBusTest, ATerminalThatHangsCostsTheTaskControllerNothing)
{
	// It neither reads nor speaks; and one that still speaks, but does not read
	for (const bool speaks : { false, true })
	{
		Terminal hung(bus.get_port(), "hung", speaks, false);
		std::this_thread::sleep_for(100ms);
		auto longest = Clock::duration::zero();
		isobus::CANMessageFrame frame = {};
		for (std::uint32_t i = 0; i < 40000; i++)
		{
			adapter->hear(numbered(0x18FF0080, i));
			const auto start = Clock::now();
			ASSERT_TRUE(read(frame));
			ASSERT_EQ(i, number_of(frame.data));
			if (0 == i % 50)
			{
				ASSERT_TRUE(bus.write_frame(numbered(0x18FF00F7, i)));
			}
			longest = std::max(longest, Clock::now() - start);
		}
		EXPECT_LT(longest, 100ms);
		// It has lost its place, so another one gets in
		EXPECT_TRUE(within(3000ms, [&]() {
			Terminal next(bus.get_port());
			return within(100ms, [&]() { return next.is_linked(); });
		}))
		  << "speaks: " << speaks;
	}
}

TEST_F(SharedBusTest, TheTerminalHearsTheTaskControllerNoSoonerThanTheBusCarriesIt)
{
	// The task controller hands over its pages as fast as the terminal takes them. If the terminal heard them before the
	// bus carried them, thousands would wait in the adapter, and the commands for the sections behind them.
	static constexpr std::uint32_t MANY = 600;
	Terminal terminal(bus.get_port());
	link(terminal);
	const auto start = Clock::now();
	for (std::uint32_t i = 0; i < MANY; i++)
	{
		ASSERT_TRUE(bus.write_frame(numbered(0x18FF00F7, i)));
	}
	adapter->hear(numbered(0x18FF0080, 0));
	ASSERT_TRUE(within(3000ms, [&]() { return MANY + 1 == terminal.get_frames().size(); })) << terminal.get_frames().size();
	const auto took = Clock::now() - start;
	EXPECT_GE(took, MANY * 131 * 4us) << "131 bits at 250 kbit/s, at the least";
	EXPECT_LT(took, 1000ms);
	std::uint32_t expected = 0;
	std::size_t implementAt = 0;
	const auto frames = terminal.get_frames();
	for (std::size_t i = 0; i < frames.size(); i++)
	{
		if (0x18FF0080 == frames[i].id)
		{
			implementAt = i;
			continue;
		}
		ASSERT_EQ(expected, number_of(frames[i].data));
		expected++;
	}
	EXPECT_LT(implementAt, MANY / 2) << "what the adapter heard was on the bus already";
}

TEST_F(SharedBusTest, OldFramesOfTheAdapterDoNotHoldTheTaskControllerBack)
{
	Terminal terminal(bus.get_port());
	link(terminal);
	for (std::uint32_t i = 0; i < 500; i++)
	{
		ASSERT_TRUE(bus.write_frame(numbered(0x18FF00F7, i)));
	}
	// The adapter hands over what it heard long ago, all at once
	isobus::CANMessageFrame frame = {};
	for (std::uint32_t i = 0; i < 4000; i++)
	{
		adapter->hear(numbered(0x18FF0080, i));
		ASSERT_TRUE(read(frame));
	}
	ASSERT_TRUE(bus.write_frame(numbered(0x18FF10F7, 0)));
	EXPECT_TRUE(within(1000ms, [&]() {
		const auto frames = terminal.get_frames();
		return !frames.empty() && 0x18FF10F7 == frames.back().id;
	}));
}

TEST_F(SharedBusTest, ALongAnswerOfTheTerminalArrivesWhole)
{
	static constexpr std::uint32_t MANY = 255; // As much as one clear-to-send may ask for
	Terminal terminal(bus.get_port());
	link(terminal);
	for (std::uint32_t i = 0; i < MANY; i++)
	{
		terminal.send(numbered(0x18FF0026, i));
	}
	isobus::CANMessageFrame frame = {};
	for (std::uint32_t i = 0; i < MANY; i++)
	{
		ASSERT_TRUE(read(frame));
		ASSERT_EQ(i, number_of(frame.data));
	}
}

TEST_F(SharedBusTest, ATerminalThatFloodsLeavesTheBusToTheTaskController)
{
	Terminal terminal(bus.get_port());
	link(terminal);
	std::atomic_bool flood = { true };
	std::thread flooding([&]() {
		for (std::uint32_t i = 0; flood; i++)
		{
			terminal.send(numbered(0x18FF0026, i));
		}
	});
	auto longest = Clock::duration::zero();
	const auto start = Clock::now();
	std::uint32_t own = 0;
	while (Clock::now() < start + 1000ms)
	{
		const auto before = Clock::now();
		adapter->hear(numbered(0x18FF0080, own));
		EXPECT_TRUE(bus.write_frame(numbered(0x18FF00F7, own++)));
		isobus::CANMessageFrame frame = {};
		while (bus.read_frame(frame) && 0x18FF0080 != frame.identifier && Clock::now() < start + 1000ms)
		{
		}
		longest = std::max(longest, Clock::now() - before);
		std::this_thread::sleep_for(1ms);
	}
	const auto took = Clock::now() - start;
	const std::size_t ofTerminal = adapter->get_written().size() - own;
	flood = false;
	flooding.join();
	EXPECT_GT(ofTerminal, 300u);
	// The bus carries about 1900 frames a second; half of them, and what it may be ahead
	EXPECT_LT(ofTerminal, 950 * std::chrono::duration<double>(took).count() + 100);
	EXPECT_LT(longest, 200ms);
}

TEST_F(SharedBusTest, ASecondTerminalIsToldWhoHasTheBus)
{
	Terminal first(bus.get_port(), "AgOpenGPS");
	link(first);
	Terminal second(bus.get_port(), "another");
	EXPECT_TRUE(within(1000ms, [&]() { return second.is_closed(); }));
	EXPECT_EQ(aow::link::Busy, second.get_reason());
	EXPECT_EQ("in use by AgOpenGPS", second.get_last_words());
	std::this_thread::sleep_for(1200ms);
	EXPECT_TRUE(first.is_linked());
}

TEST_F(SharedBusTest, ATerminalThatLeftMakesRoom)
{
	for (int i = 0; i < 5; i++)
	{
		Terminal terminal(bus.get_port());
		link(terminal);
	}
}

TEST_F(SharedBusTest, WhatTheAdapterDoesNotTakeWaitsAMomentAndNeverComesLate)
{
	Terminal terminal(bus.get_port());
	link(terminal);
	isobus::CANMessageFrame frame = {};
	adapter->takes = false;
	terminal.send(numbered(0x18FF0026, 1));
	std::this_thread::sleep_for(40ms);
	adapter->takes = true;
	ASSERT_TRUE(read(frame));
	EXPECT_EQ(1u, number_of(frame.data));

	adapter->takes = false;
	terminal.send(numbered(0x18FF0026, 2));
	std::this_thread::sleep_for(300ms);
	adapter->takes = true;
	EXPECT_FALSE(read(frame, 200ms)) << "the task controller heard what never was on the bus";
	ASSERT_EQ(1u, adapter->get_written().size());
	terminal.send(numbered(0x18FF0026, 3));
	ASSERT_TRUE(read(frame));
	EXPECT_EQ(3u, number_of(frame.data));
}

TEST_F(SharedBusTest, TheTerminalLearnsThatTheAdapterIsGone)
{
	Terminal terminal(bus.get_port());
	link(terminal);
	EXPECT_TRUE(within(1000ms, [&]() { return aow::link::ErrorActive == terminal.get_state(); }));
	adapter->valid = false;
	EXPECT_TRUE(within(1000ms, [&]() { return aow::link::Down == terminal.get_state(); }));
	adapter->valid = true;
	EXPECT_TRUE(within(1000ms, [&]() { return aow::link::ErrorActive == terminal.get_state(); }));
	adapter->hear(numbered(0x18FF0080, 9));
	isobus::CANMessageFrame frame = {};
	EXPECT_TRUE(read(frame, 2000ms));
}

TEST_F(SharedBusTest, ItSaysGoodbyeAndCanBeOpenedAgain)
{
	for (int i = 0; i < 3; i++)
	{
		bus.open();
		Terminal terminal(bus.get_port());
		link(terminal);
		const auto start = Clock::now();
		bus.close();
		EXPECT_LT(Clock::now() - start, 1000ms);
		EXPECT_TRUE(within(1000ms, [&]() { return terminal.is_closed(); }));
		EXPECT_EQ(aow::link::ShuttingDown, terminal.get_reason()) << "round " << i;
		EXPECT_FALSE(bus.write_frame(numbered(0x18FF00F7, 1)));
	}
}

TEST_F(SharedBusTest, ItSaysGoodbyeBehindWhatIsStillOnItsWay)
{
	Terminal terminal(bus.get_port(), "slow", true, false);
	std::this_thread::sleep_for(100ms);
	isobus::CANMessageFrame frame = {};
	for (std::uint32_t i = 0; i < 3500; i++)
	{
		adapter->hear(numbered(0x18FF0080, i));
		ASSERT_TRUE(read(frame));
	}
	std::thread closing([this]() { bus.close(); });
	std::this_thread::sleep_for(200ms); // It has said its last words by now, and waits 300 ms for the other side
	terminal.start_reading();
	closing.join();
	EXPECT_TRUE(within(1000ms, [&]() { return terminal.is_closed(); }));
	EXPECT_EQ(aow::link::ShuttingDown, terminal.get_reason());
}

TEST_F(SharedBusTest, AnAdapterThatWasLostIsOpenedAgain)
{
	adapter->valid = false;
	bus.open();
	EXPECT_TRUE(bus.get_is_valid());
	EXPECT_EQ(2, adapter->opened);
	EXPECT_EQ(1, adapter->closed);
	bus.open();
	EXPECT_EQ(2, adapter->opened) << "it is open already";
	Terminal terminal(bus.get_port());
	link(terminal);
	bus.close();
	bus.close();
	EXPECT_EQ(2, adapter->closed) << "some drivers cannot be closed twice";
}

TEST_F(SharedBusTest, WithoutThePortTheTaskControllerWorksAndTakesItWhenItIsFree)
{
	auto otherAdapter = std::make_shared<MadeUpAdapter>();
	SharedBus other(otherAdapter, bus.get_port());
	other.open();
	EXPECT_EQ(0, other.get_port());
	EXPECT_TRUE(other.write_frame(numbered(0x18FF00F7, 1)));
	otherAdapter->hear(numbered(0x18FF0080, 2));
	isobus::CANMessageFrame frame = {};
	EXPECT_TRUE(within(1000ms, [&]() { return other.read_frame(frame); }));
	bus.close();
	EXPECT_TRUE(within(4000ms, [&]() { return 0 != other.get_port(); }));
	Terminal terminal(other.get_port());
	link(terminal);
}

TEST(SharedBus, AnAdapterThatDoesNotOpenStaysClosed)
{
	auto adapter = std::make_shared<MadeUpAdapter>();
	adapter->opens = false;
	SharedBus bus(adapter, 0);
	bus.open();
	EXPECT_FALSE(bus.get_is_valid());
	EXPECT_EQ(0, bus.get_port());
	EXPECT_FALSE(bus.write_frame(numbered(0x18FF00F7, 1)));
	bus.close();
}

TEST(SharedBus, AnAdapterThatIsStillStartingOpensOnALaterTry)
{
	auto adapter = std::make_shared<MadeUpAdapter>();
	adapter->opens = false;
	SharedBus bus(adapter, 0);
	bus.open();
	bus.open();
	EXPECT_FALSE(bus.get_is_valid());
	adapter->opens = true;
	bus.open();
	EXPECT_TRUE(bus.get_is_valid());
	EXPECT_NE(0, bus.get_port());
	EXPECT_TRUE(bus.write_frame(numbered(0x18FF00F7, 1)));
}

TEST(SharedBus, TheKindOfTheRealAdapterCanBeAskedFor)
{
	// The task controller waits longer for a CANlink than for the others, and has to see it through the class around it
	const std::shared_ptr<isobus::CANHardwarePlugin> adapter = std::make_shared<MadeUpAdapter>();
	const std::shared_ptr<isobus::CANHardwarePlugin> shared = std::make_shared<SharedBus>(adapter, std::uint16_t(0));
	EXPECT_EQ(adapter, SharedBus::real_adapter(shared));
	EXPECT_EQ(adapter, SharedBus::real_adapter(adapter));
	EXPECT_EQ(nullptr, SharedBus::real_adapter(nullptr));
}
