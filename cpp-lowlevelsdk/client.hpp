#ifndef CPP_LOWLEVELSDK_CLIENT_HPP
#define CPP_LOWLEVELSDK_CLIENT_HPP

#include <functional>
#include <memory>

#include "oslowlevelsdk.pb.h"
#include "oslowlevelsdk.grpc.pb.h"

class OSLowLevelSdkClient {
private:
    std::unique_ptr<oslowlevelsdk::ObservatoryService::Stub> stub;

public:
    // Fills the next trajectory message, given the seconds since the mount was engaged and where it was engaged.
    // Return false to end the call and hand the mount back to the controller.
    template <typename Message>
    using NextMessage = std::function<bool(double seconds, const oslowlevelsdk::V1MountTrajectoryEvent& engaged, Message& message)>;

    explicit OSLowLevelSdkClient(const std::string& server_address, const std::string& rootCertPath, const std::string& clientCertPath, const std::string& clientKeyPath, const std::string &controllerId);

    // Calls callback for each status until it returns false, the stream ends or a read times out.
    void StreamObservatoryStatus(int minimumIntervalMicroseconds, int timeoutMilliseconds, const std::function<bool(oslowlevelsdk::V1ObservatoryStatus)>& callback);
    void ApplyMountOffsets(bool isRelative, double primaryOffsetRadians, double secondaryOffsetRadians);
    void StreamMountTrajectory(const NextMessage<oslowlevelsdk::V1MountTrajectory>& nextMessage);
    void StreamSkyTrajectory(const NextMessage<oslowlevelsdk::V1SkyTrajectory>& nextMessage);
};

#endif //CPP_LOWLEVELSDK_CLIENT_HPP
