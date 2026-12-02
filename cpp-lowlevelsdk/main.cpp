#include "client.hpp"
#include <iostream>
#include <cstdio>
#include <chrono>
#include <thread>
#include <filesystem>
#include <cmath>
#include <atomic>
#include <mutex>
#include <optional>
#include <CLI/CLI.hpp>

void setAxis(oslowlevelsdk::V1AxisTrajectory *axis, double positionRadians, double velocityRadiansPerSecond)
{
    axis->set_position_radians(positionRadians);
    axis->set_velocity_radians_per_second(velocityRadiansPerSecond);
}

// Offsets are not applied to direct gotos, so this holds the mount where it is with a trajectory call and steps the
// offsets around a square.
void runOffsetDemo(OSLowLevelSdkClient& client, double offsetAmplitudeArcsec, int offsetIntervalMillisec)
{
    double amplitudeRadians = offsetAmplitudeArcsec / 3600.0 * M_PI / 180;
    const double square[4][2] = {{amplitudeRadians, 0}, {amplitudeRadians, amplitudeRadians}, {0, amplitudeRadians}, {0, 0}};

    int step = -1;
    client.StreamMountTrajectory([&](double seconds, const auto& engaged, auto& message) {
        int currentStep = static_cast<int>(seconds * 1000 / offsetIntervalMillisec) % 4;
        if (currentStep != step) {
            step = currentStep;
            std::cout << "Offsetting by " << square[step][0] << ", " << square[step][1] << std::endl;
            client.ApplyMountOffsets(false, square[step][0], square[step][1]);
        }
        setAxis(message.mutable_primary(), engaged.primary_position_radians(), 0);
        setAxis(message.mutable_secondary(), engaged.secondary_position_radians(), 0);
        return true;
    });
}

// Moves the primary axis at a constant rate from where the mount is, in raw axis angles (no mount model).
void runTrackDemo(OSLowLevelSdkClient& client)
{
    double rateRadians = 15 / 3600.0 * M_PI / 180;

    client.StreamMountTrajectory([&](double seconds, const auto& engaged, auto& message) {
        setAxis(message.mutable_primary(), engaged.primary_position_radians() + rateRadians * seconds, rateRadians);
        setAxis(message.mutable_secondary(), engaged.secondary_position_radians(), 0);
        return seconds < 30;
    });
}

// Follows a point moving across the sky in azimuth and elevation, like a satellite, starting where the mount points.
// The trajectory call reports raw axis angles only, so a status stream runs alongside to tell where the mount points.
void runSkyDemo(OSLowLevelSdkClient& client)
{
    std::mutex statusMutex;
    std::optional<oslowlevelsdk::V1ObservatoryStatus> latestStatus;
    std::atomic<bool> done = false;
    std::thread statusStream([&] {
        client.StreamObservatoryStatus(100000, 10000, [&](oslowlevelsdk::V1ObservatoryStatus status) {
            std::lock_guard lock(statusMutex);
            latestStatus = status;
            return !done;
        });
    });
    auto latest = [&] {
        std::lock_guard lock(statusMutex);
        return latestStatus;
    };

    for (int i = 0; i < 50 && !latest(); i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    if (latest()) {
        double azimuthRate = 0.1 * M_PI / 180;
        double elevationRate = 0.05 * M_PI / 180;
        double startAzimuth = NAN;
        double startElevation = NAN;

        client.StreamSkyTrajectory([&](double seconds, const auto&, auto& message) {
            if (std::isnan(startAzimuth)) {
                auto status = latest();
                startAzimuth = status->apparent_mount_azimuth_radians();
                startElevation = status->apparent_mount_elevation_radians();
            }
            auto *horizontal = message.mutable_horizontal();
            setAxis(horizontal->mutable_azimuth(), startAzimuth + azimuthRate * seconds, azimuthRate);
            setAxis(horizontal->mutable_elevation(), startElevation + elevationRate * seconds, elevationRate);
            // The status elevation already includes atmospheric refraction
            horizontal->set_refracted(true);
            return seconds < 30;
        });
    }
    else {
        std::cerr << "No observatory status received" << std::endl;
    }

    done = true;
    statusStream.join();
}

void runStreamingDemo(OSLowLevelSdkClient& client, int minIntervalMicrosec, int timeoutMillisec)
{
    std::cout << "# NumReceivedMessages, DC Time (seconds since 1970), Received time (seconds since 1970), DC Timestamp Age (msec), DC Timestamp Interval (msec), Receive time interval (msec), Azimuth, Altitude\n";

    double lastDcTimestampSeconds = 0;
    double lastReceiveTimeSeconds = 0;
    int messageCount = 0;
    client.StreamObservatoryStatus(minIntervalMicrosec, timeoutMillisec,
            [&lastDcTimestampSeconds, &lastReceiveTimeSeconds, &messageCount](oslowlevelsdk::V1ObservatoryStatus status) {
        auto receivedAtSystemTime = std::chrono::system_clock::now();
        auto receivedAtSystemTimeSeconds = std::chrono::duration<double>(receivedAtSystemTime.time_since_epoch()).count();

        double messageDcTimestampSeconds = status.timestamp().seconds() + (status.timestamp().nanos() / 1000000000.0);

        double timestampAgeMsec = (receivedAtSystemTimeSeconds - messageDcTimestampSeconds) * 1000;

        if (lastDcTimestampSeconds > 0) {
            double messageTimestampIntervalMsec = (messageDcTimestampSeconds - lastDcTimestampSeconds) * 1000;
            double receiveTimeIntervalMsec = (receivedAtSystemTimeSeconds - lastReceiveTimeSeconds) * 1000;

            double azDegs = status.apparent_mount_azimuth_radians() * 180 / 3.14159;
            double altDegs = status.apparent_mount_elevation_radians() * 180 / 3.14159;
            
            printf("%d, %.6f, %.6f, %.3f, %.3f, %.3f, %.4f, %.4f\n",
                    messageCount,
                    messageDcTimestampSeconds,
                    receivedAtSystemTimeSeconds,
                    timestampAgeMsec,
                    messageTimestampIntervalMsec,
                    receiveTimeIntervalMsec,
                    azDegs,
                    altDegs
                    );
        }

        messageCount++;
        lastDcTimestampSeconds = messageDcTimestampSeconds;
        lastReceiveTimeSeconds = receivedAtSystemTimeSeconds;
        return true;
    });
}

int main(int argc, char *argv[]) {
    CLI::App app{"gRPC Client for Observatory API"};
    app.formatter(std::make_shared<CLI::Formatter>());

    std::string serverAddress;
    app.add_option("server", serverAddress, "API server address")->required();

    int port = 50099;
    app.add_option("--port", port, "API server port number (default: 50099)");

    int minIntervalMicrosec = 0;
    app.add_option("--min-interval", minIntervalMicrosec,
        "Minimum interval between streamed messages, in microseconds\n"
        "(default: 0 = as fast as possible)");

    int timeoutMillisec = 10000;
    app.add_option("--timeout", timeoutMillisec, "Timeout in milliseconds (default: 10000)");


    std::string certRootPath = "./certs";
    app.add_option("--cert-dir", certRootPath, "Path to the directory containing certificates and key")->default_str("./certs");

    std::string controllerId;
    app.add_option("--controller-id", controllerId,
        "The UUID of the controller.\n"
        "TIP: You can read this from your certificate file as follows:\n"
        "openssl x509 -in client_cert.pem -noout -text | grep nodeControllerId\n"
    )->required();

    bool demoOffsets = false;
    app.add_flag("--demo-offsets", demoOffsets, "Run offset demo");

    double offsetAmplitudeArcsec = 10;
    app.add_option("--offset-amplitude", offsetAmplitudeArcsec, "Ampltiude of offsets (arcsec)");

    int offsetIntervalMillisec = 500;
    app.add_option("--offset-interval", offsetIntervalMillisec, "Interval between offsets (milliseconds)");

    bool demoTrack = false;
    app.add_flag("--demo-track", demoTrack, "Run raw axis trajectory demo (moves the mount)");

    bool demoSky = false;
    app.add_flag("--demo-sky", demoSky, "Run sky trajectory demo (moves the mount)");


    CLI11_PARSE(app, argc, argv);

    std::string rootCertPath = certRootPath + "/root_cert.pem";
    std::string clientCertPath = certRootPath + "/client_cert.pem";
    std::string clientKeyPath = certRootPath + "/client_key.pem";

    if (!std::filesystem::exists(rootCertPath)) {
        std::cerr << "Root certificate file not found: " << rootCertPath << std::endl;
        return 1;
    }

    if (!std::filesystem::exists(clientCertPath)) {
        std::cerr << "Client certificate file not found: " << clientCertPath << std::endl;
        return 1;
    }

    if (!std::filesystem::exists(clientKeyPath)) {
        std::cerr << "Client key file not found: " << clientKeyPath << std::endl;
        return 1;
    }

    std::string serverAddressWithPort = serverAddress + ":" + std::to_string(port);

    std::cerr << "Connecting to " << serverAddressWithPort << "..." << std::endl;
    OSLowLevelSdkClient client(serverAddressWithPort, rootCertPath, clientCertPath, clientKeyPath, controllerId);

    if (demoOffsets) {
        runOffsetDemo(client, offsetAmplitudeArcsec, offsetIntervalMillisec);
    }
    else if (demoTrack) {
        runTrackDemo(client);
    }
    else if (demoSky) {
        runSkyDemo(client);
    }
    else {
        runStreamingDemo(client, minIntervalMicrosec, timeoutMillisec);
    }    

    return 0;
}
