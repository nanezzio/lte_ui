#include <gnuradio/blocks/add_blk.h>
#include <gnuradio/blocks/multiply_const.h>
#include <gnuradio/blocks/throttle.h>
#include <gnuradio/gr_complex.h>
#include <gnuradio/top_block.h>
#include <gnuradio/zeromq/rep_sink.h>
#include <gnuradio/zeromq/req_source.h>

#include <chrono>
#include <csignal>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
volatile std::sig_atomic_t stopped = 0;

// Обработчик SIGINT/SIGTERM: просит основной цикл остановиться.
void stop(int) { stopped = 1; }

// Подключается к TX-порту srsRAN и запрашивает блоки I/Q-отсчётов.
auto source(int port)
{
    auto address = std::string("tcp://127.0.0.1:") + std::to_string(port);
    return gr::zeromq::req_source::make(sizeof(gr_complex), 1, address.data(), 100, false, -1, false);
}

// Открывает порт для RX srsRAN и отдаёт I/Q-отсчёты по его запросам.
auto sink(int port)
{
    auto address = std::string("tcp://127.0.0.1:") + std::to_string(port);
    return gr::zeromq::rep_sink::make(sizeof(gr_complex), 1, address.data(), 100, false, -1, true);
}

// Собирает и запускает виртуальный радиоканал между станцией и UE.
void run(const std::vector<int>& ports)
{
    constexpr double sampleRate = 23.04e6;
    // N = (число портов - 2) / 2. При N >= 3 темп передачи = sampleRate / 1.5.
    // Номинальная частота отсчётов в srsRAN при этом не меняется.
    const double pace = ports.size() >= 8 ? sampleRate / 1.5 : sampleRate;
    auto graph = gr::make_top_block("LTE I/Q broker");
    auto downlink = gr::blocks::throttle::make(sizeof(gr_complex), pace, true);
    auto uplink = gr::blocks::add_cc::make();
    graph->connect(source(ports[0]), 0, downlink, 0);

    // Для UE с индексом k (с нуля): TX = ports[2 + 2*k], RX = ports[3 + 2*k].
    for (std::size_t i = 2; i < ports.size(); i += 2) {
        // Downlink: DL_UE[k] = 0.1 * DL_eNB. Коэффициент уменьшает амплитуду.
        auto dlGain = gr::blocks::multiply_const_cc::make(0.1f);
        auto ulGain = gr::blocks::multiply_const_cc::make(0.1f);
        graph->connect(downlink, 0, dlGain, 0);
        graph->connect(dlGain, 0, sink(ports[i + 1]), 0);
        graph->connect(source(ports[i]), 0, ulGain, 0);
        // Номер входа сумматора: k = (i - 2) / 2.
        graph->connect(ulGain, 0, uplink, (i - 2) / 2);
    }

    // Uplink: UL_eNB = 0.1 * (UL_UE[0] + ... + UL_UE[N-1]) для каждого отсчёта.
    auto clock = gr::blocks::throttle::make(sizeof(gr_complex), pace, true);
    graph->connect(uplink, 0, clock, 0);
    graph->connect(clock, 0, sink(ports[1]), 0);
    graph->start();
    std::cout << "I/Q broker started" << std::endl;
    while (!stopped)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    graph->stop();
    graph->wait();
}
}

// Читает и проверяет порты, подключает обработчики сигналов и запускает брокер.
int main(int argc, char** argv)
{
    try {
        // argc = 1 (имя программы) + 2 (порты eNB) + 2*N (порты UE), N >= 2.
        if (argc < 7 || (argc - 3) % 2 != 0)
            throw std::invalid_argument("Usage: lte-lab-broker ENB_TX ENB_RX UE_TX UE_RX ...");
        std::vector<int> ports;
        for (int i = 1; i < argc; ++i) {
            const int port = std::stoi(argv[i]);
            if (port < 1 || port > 65535)
                throw std::invalid_argument("Invalid ZeroMQ port");
            ports.push_back(port);
        }
        std::signal(SIGINT, stop);
        std::signal(SIGTERM, stop);
        run(ports);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
