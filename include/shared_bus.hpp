/**
 * @brief Lets a virtual terminal on this computer use the CAN adapter which the task controller holds
 */

#pragma once

#include "isobus/hardware_integration/can_hardware_plugin.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

/// @brief A CAN driver around the real one, which shares its adapter with one virtual terminal on this computer
/// @details Most adapters can only be opened by one program. The terminal, for example the one in AgOpenGPS, connects
/// to a port on the loopback address instead (the AOW link, see lib/aow-link) and gets every frame from there.
///
/// The task controller and the terminal have to see each other as well, like two devices on the bus do, but an
/// adapter does not hear itself. So a frame of the task controller also goes to the terminal, and a frame of the
/// terminal also goes to the task controller, each once the adapter took it.
///
/// Nothing of the task controller waits for the terminal, and without a terminal this only passes the frames on.
/// The terminal gets a frame of the task controller only when the bus can have carried it, and may use half of the bus.
class SharedBus : public isobus::CANHardwarePlugin
{
public:
	static constexpr std::uint16_t DEFAULT_PORT = 2323;

	/// @param adapter The driver of the real adapter
	/// @param port The port on the loopback address for the terminal, 0 for any free one
	explicit SharedBus(std::shared_ptr<isobus::CANHardwarePlugin> adapter, std::uint16_t port = DEFAULT_PORT);
	~SharedBus() override;

	std::string get_name() const override;
	bool get_is_valid() const override;
	void close() override;
	void open() override;
	bool read_frame(isobus::CANMessageFrame &canFrame) override;
	bool write_frame(const isobus::CANMessageFrame &canFrame) override;
	std::string get_last_error() const override;

	/// @returns The port which the terminal can connect to, 0 while there is none
	std::uint16_t get_port() const;

	/// @returns The driver of the real adapter: the one inside when canDriver is a SharedBus, otherwise canDriver itself.
	/// For a question about the kind of the adapter, which the class around it would hide.
	static std::shared_ptr<isobus::CANHardwarePlugin> real_adapter(const std::shared_ptr<isobus::CANHardwarePlugin> &canDriver);

private:
	class Link;

	/// How many frames wait for the task controller. More stay in the adapter's driver, as they do without this class.
	static constexpr std::size_t MAX_RECEIVED = 512;

	void read_adapter();
	bool write_to_adapter(const isobus::CANMessageFrame &canFrame);
	bool write_from_terminal(const isobus::CANMessageFrame &canFrame);

	const std::shared_ptr<isobus::CANHardwarePlugin> adapter;
	const std::uint16_t port;
	std::unique_ptr<Link> link;
	std::thread reader;
	std::atomic_bool running = { false };
	bool opened = false; ///< The adapter was opened, and not closed since

	std::mutex writeMutex; ///< The drivers expect one writer, but the terminal's frames come from another thread

	std::mutex receivedMutex;
	std::condition_variable receivedChanged;
	std::deque<isobus::CANMessageFrame> received; ///< For the task controller, from the adapter and from the terminal
};
