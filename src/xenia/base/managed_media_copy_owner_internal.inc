// Included by host_storage.cc so the copy owner borrows the same native
// descriptor, lease, durable snapshot and physical admission primitives.

#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
namespace {
namespace copy_wire = managed_media_copy;
constexpr auto kCopyStore = ".xenia-media-copies-v1";
constexpr auto kCopyOwnerMarker = "owner.v1";
constexpr std::string_view kCopyOwnerMagic = "XENIA-MEDIA-COPIES-1\n";

std::string CopyMarker(const copy_wire::OwnerIdentity& owner) {
  return std::string(kCopyOwnerMagic) + owner.nonce + "\n" +
         std::to_string(owner.filesystem) + "\n" +
         std::to_string(owner.directory) + "\n";
}

std::string_view CopyMarkerNonce(std::span<const uint8_t> bytes) {
  const std::string_view text(reinterpret_cast<const char*>(bytes.data()),
                              bytes.size());
  if (!text.starts_with(kCopyOwnerMagic) ||
      text.size() < kCopyOwnerMagic.size() + 32) {
    return {};
  }
  const auto nonce = text.substr(kCopyOwnerMagic.size(), 32);
  return copy_wire::StageLeaf(nonce).empty() ? std::string_view{} : nonce;
}

bool CopyCanceled(const std::atomic<bool>* canceled) {
  return canceled && canceled->load(std::memory_order_acquire);
}

struct CopyTree {
  explicit CopyTree(std::string name) : leaf(std::move(name)) {}

  std::string leaf;
  RemovalNode native;
  std::vector<copy_wire::ObservedMember> rows;
  bool exists = false;

  copy_wire::TreeObservation View(uint64_t filesystem,
                                  bool durable = false) const {
    if (!exists) {
      return {.state = copy_wire::TreeState::kAbsent,
              .leaf = leaf,
              .filesystem = filesystem,
              .durable = durable};
    }
    return {.state = copy_wire::TreeState::kPresent,
            .leaf = leaf,
            .filesystem = filesystem,
            .inode = uint64_t(native.identity.st_ino),
            .mode = uint32_t(native.identity.st_mode),
            .members = rows,
            .durable = durable};
  }
};

std::error_code ObserveCopyMembers(
    RemovalNode& node, const std::filesystem::path& relative,
    std::vector<copy_wire::ObservedMember>& rows) {
  const auto& info = node.identity;
  if (info.st_uid != geteuid() || (info.st_mode & 077) ||
      (!S_ISDIR(info.st_mode) && !S_ISREG(info.st_mode)) ||
      (S_ISREG(info.st_mode) && (info.st_nlink != 1 || info.st_size < 0))) {
    return Error(std::errc::permission_denied);
  }
  if (!relative.empty()) {
    const bool directory = S_ISDIR(info.st_mode);
    copy_wire::Member member{.relative = path_to_utf8(relative),
                             .kind = directory ? copy_wire::NodeKind::kDirectory
                                               : copy_wire::NodeKind::kFile,
                             .inode = uint64_t(info.st_ino),
                             .mode = uint32_t(info.st_mode),
                             .bytes = directory ? 0 : uint64_t(info.st_size)};
    if (!directory) {
      const int fd = fcntl(node.directory.value, F_DUPFD_CLOEXEC, 0);
      if (fd < 0) {
        return NativeError();
      }
      auto handle = FileHandle::AdoptNative(fd, false);
      std::error_code error;
      const auto stamps = QueryRetainedFileMetadata(*handle, error);
      struct stat current;
      if (error || !stamps || fstat(node.directory.value, &current) ||
          !SameFlushTreeStat(info, current) || stamps->size != member.bytes) {
        return error ? error : Error(std::errc::state_not_recoverable);
      }
      member.written = stamps->write_timestamp;
      member.changed = stamps->change_timestamp;
    }
    rows.push_back({std::move(member), uint64_t(info.st_nlink)});
  }
  std::ranges::sort(node.children, {}, &RemovalNode::name);
  for (auto& child : node.children) {
    if (auto error = ObserveCopyMembers(child, relative / child.name, rows)) {
      return error;
    }
  }
  return {};
}

bool SameCopyTree(const RemovalNode& observed, const FlushTreeNode& flushed) {
  if (observed.name != flushed.name ||
      !SameFlushTreeStat(observed.identity, flushed.identity) ||
      observed.children.size() != flushed.children.size()) {
    return false;
  }
  for (size_t i = 0; i != observed.children.size(); ++i) {
    if (!SameCopyTree(observed.children[i], flushed.children[i])) {
      return false;
    }
  }
  return true;
}

}  // namespace

struct ManagedMediaCopyOwner::State {
  enum class Goal { kRecover, kBeginRemoval, kRemove };

  explicit State(std::shared_ptr<const Registration> registered)
      : registration(std::move(registered)),
        catalog(registration->catalog_),
        recovery(registration->recovery_),
        root(registration->root_),
        marker(registration->marker_),
        identity(registration->identity_) {}
  ~State() {
    if (writer) {
      writer->copy_operation_.store(false, std::memory_order_release);
    }
  }

  std::shared_ptr<const Registration> registration;
  const std::shared_ptr<const MediaReferenceStore::Metadata>& catalog;
  const std::shared_ptr<const SnapshotRecoveryOwner>& recovery;
  const std::shared_ptr<HostStorageRoot>& root;
  const std::shared_ptr<const HostStorageSnapshotToken>& marker;
  const copy_wire::OwnerIdentity& identity;
  std::shared_ptr<const MediaReferenceStore::WriterLease> writer;

  std::unique_ptr<HostStorageSpace::MutationGuard> Begin(
      std::error_code& error) const {
    if (!writer || global_critical_region::is_held_by_current_thread()) {
      error = Error(std::errc::operation_not_permitted);
      return {};
    }
    auto guard = root->state_->space->Begin(root->path(), error,
                                            root->directory_identity());
    if (!guard || (error = root->Validate())) {
      return {};
    }
    return guard;
  }

  std::error_code CheckMarker() const {
    Fd current(openat(root->state_->directory, kCopyOwnerMarker,
                      O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (current.value < 0) {
      return NativeError();
    }
    if (auto error = ConfinedMount(current.value, root->state_->mount)) {
      return error;
    }
    return SnapshotMatches(current.value, *marker);
  }

  std::shared_ptr<const HostStorageSnapshotToken> ReadRow(
      std::string_view id, std::error_code& error) const {
    if (copy_wire::StageLeaf(id).empty()) {
      error = Error(std::errc::invalid_argument);
      return {};
    }
    return catalog->root()->CaptureSnapshot(MediaReferenceStore::Leaf(id),
                                            copy_wire::kMaximumWireBytes, error,
                                            true);
  }

  std::optional<copy_wire::Record> ReadCopy(
      const HostStorageSnapshotToken& token, std::error_code& error) const {
    if (!token.exists()) {
      error = Error(std::errc::no_such_file_or_directory);
      return {};
    }
    auto record = MediaReferenceStore::DecodeCatalogRecord(token.relative(),
                                                           token.bytes());
    auto* copy = record ? std::get_if<copy_wire::Record>(&*record) : nullptr;
    if (!copy || copy->owner != identity) {
      error = Error(std::errc::permission_denied);
      return {};
    }
    return std::move(*copy);
  }

  std::unique_ptr<HostStorageSnapshotBatch> BeginRow(
      std::shared_ptr<const HostStorageSnapshotToken> token,
      std::error_code& error) const {
    if (!writer || token->root() != catalog->root() ||
        root->state_->space != token->root()->state_->space) {
      error = Error(std::errc::permission_denied);
      return {};
    }
    const auto observed = catalog->root()->ObserveSnapshotDurability(*token);
    if (observed.error || !observed.durable) {
      error = observed.error ? observed.error : Error(std::errc::io_error);
      return {};
    }
    auto batch =
        catalog->root()->ValidateSnapshotBatch({std::move(token)}, error);
    if (!batch || (error = root->Validate()) || (error = CheckMarker())) {
      return {};
    }
    return batch;
  }

  std::error_code Persist(
      std::shared_ptr<const HostStorageSnapshotToken> previous,
      const copy_wire::Record& next, CatalogResult& catalog_result) const {
    const auto bytes = copy_wire::Encode(next);
    if (bytes.empty()) {
      return Error(std::errc::invalid_argument);
    }
    const auto result = SnapshotPublisher::PublishMediaReference(
        *recovery, std::move(previous), bytes, nullptr);
    if (result.published || result.durable) {
      catalog_result.phase = next.phase;
      catalog_result.published |= result.published;
      catalog_result.durable = result.durable;
      catalog_result.erased = false;
    }
    return result.error     ? result.error
           : result.durable ? std::error_code{}
                            : Error(std::errc::io_error);
  }

  std::error_code Probe(CopyTree& tree) const {
    struct stat named;
    const int owner = root->state_->directory;
    if (fstatat(owner, tree.leaf.c_str(), &named, AT_SYMLINK_NOFOLLOW)) {
      return errno == ENOENT ? std::error_code{} : NativeError();
    }
    if (!S_ISDIR(named.st_mode)) {
      return Error(std::errc::state_not_recoverable);
    }
    RemovalBudget budget{.remaining = copy_wire::kMaximumMembers + 1};
    auto error = PreflightRemoval(owner, tree.leaf, true, root->state_->device,
                                  root->state_->mount, tree.native, &budget);
    if (error || !SameNode(named, tree.native.identity)) {
      return error ? error : Error(std::errc::state_not_recoverable);
    }
    error = ObserveCopyMembers(tree.native, {}, tree.rows);
    if (!error) {
      std::ranges::sort(tree.rows, [](const auto& left, const auto& right) {
        return left.member.relative < right.member.relative;
      });
      tree.exists = true;
    }
    return error;
  }

  const copy_wire::Member* Find(const copy_wire::Record& record,
                                std::string_view relative) const {
    const auto row = std::ranges::lower_bound(record.members, relative, {},
                                              &copy_wire::Member::relative);
    return row != record.members.end() && row->relative == relative ? &*row
                                                                    : nullptr;
  }

  std::optional<copy_wire::Record> MakeStage(const ImportRequest& request,
                                             const MediaCopySource& source,
                                             std::error_code& error) const {
    copy_wire::Record record{.id = request.id,
                             .name = request.name,
                             .device_id = request.device_id,
                             .mass_slot = request.mass_slot,
                             .input = request.kind,
                             .phase = copy_wire::Phase::kPreparing,
                             .owner = identity};
    if (source.members().size() > copy_wire::kMaximumMembers) {
      error = Error(std::errc::value_too_large);
      return {};
    }

    // Validate the complete planned shape before allocating anything. The
    // temporary synthetic ordinals here are replaced by the actual inodes
    // under native admission before this record can be persisted.
    uint64_t next = 1;
    const auto next_ordinal = [&]() {
      if (next == identity.directory) {
        ++next;
      }
      return next++;
    };
    record.tree_inode = next_ordinal();
    record.tree_mode = S_IFDIR | 0700;
    uint64_t bound = kMetadataAllowance + 3 * copy_wire::kMaximumWireBytes;
    for (const auto& member : source.members()) {
      if (bound > UINT64_MAX - kMetadataAllowance ||
          member.bytes > UINT64_MAX - kMetadataAllowance - bound) {
        error = Error(std::errc::value_too_large);
        return {};
      }
      bound += kMetadataAllowance + member.bytes;
      record.members.push_back(
          {.relative = path_to_utf8(member.relative),
           .kind = member.directory ? copy_wire::NodeKind::kDirectory
                                    : copy_wire::NodeKind::kFile,
           .inode = next_ordinal(),
           .mode = uint32_t(member.directory ? S_IFDIR | 0700 : S_IFREG | 0600),
           .bytes = member.bytes});
    }
    std::ranges::sort(record.members, {}, &copy_wire::Member::relative);
    if (copy_wire::Encode(record).empty()) {
      error = Error(std::errc::invalid_argument);
      return {};
    }
    auto guard = Begin(error);
    if (!guard || (error = CheckMarker()) || (error = guard->Admit(bound))) {
      return {};
    }
    const int owner = root->state_->directory;
    const auto stage = copy_wire::StageLeaf(record.id);
    const auto payload = copy_wire::PayloadLeaf(record.id);
    struct stat info;
    if (!fstatat(owner, payload.c_str(), &info, AT_SYMLINK_NOFOLLOW)) {
      error = Error(std::errc::file_exists);
      return {};
    }
    if (errno != ENOENT || mkdirat(owner, stage.c_str(), 0700)) {
      error = NativeError();
      return {};
    }
    Fd tree(openat(owner, stage.c_str(),
                   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (tree.value < 0 || fstat(tree.value, &info)) {
      error = NativeError();
      return {};
    }
    if ((error = ConfinedMount(tree.value, root->state_->mount))) {
      return {};
    }
    record.tree_inode = uint64_t(info.st_ino);
    record.tree_mode = uint32_t(info.st_mode);
    for (auto& member : record.members) {
      std::string leaf;
      auto parent =
          Parent(tree.value, xe::to_path(member.relative), leaf, error);
      if (parent.value < 0 ||
          (error = ConfinedMount(parent.value, root->state_->mount))) {
        return {};
      }
      if (member.kind == copy_wire::NodeKind::kDirectory) {
        if (mkdirat(parent.value, leaf.c_str(), 0700)) {
          error = NativeError();
          return {};
        }
      } else {
        Fd empty(openat(parent.value, leaf.c_str(),
                        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                        0600));
        if (empty.value < 0) {
          error = NativeError();
          return {};
        }
      }
      if (fstatat(parent.value, leaf.c_str(), &info, AT_SYMLINK_NOFOLLOW)) {
        error = NativeError();
        return {};
      }
      member.inode = uint64_t(info.st_ino);
      member.mode = uint32_t(info.st_mode);
    }
    if (copy_wire::Encode(record).empty()) {
      error = Error(std::errc::state_not_recoverable);
      return {};
    }
    // Persist initial member names before any data write can rely on this row.
    FlushTreeNode created;
    size_t remaining = copy_wire::kMaximumMembers + 1;
    error = PrepareFlushTree(owner, stage, root->state_->device,
                             root->state_->mount, created, remaining);
    if (!error) {
      error = SyncFlushTree(created, false);
    }
    if (!error) {
      error = SyncFlushTree(created, true);
    }
    if (!error && SyncStorage(owner)) {
      error = NativeError();
    }
    return error ? std::nullopt : std::optional(std::move(record));
  }

  std::error_code Stream(const copy_wire::Record& record,
                         const MediaCopySource& source,
                         const std::atomic<bool>* canceled) const {
    const auto stage = copy_wire::StageLeaf(record.id);
    std::vector<uint8_t> buffer(1u << 20);
    for (size_t index = 0; index != source.members().size(); ++index) {
      const auto& src = source.members()[index];
      const auto* row = Find(record, path_to_utf8(src.relative));
      if (!row || src.bytes != row->bytes ||
          src.directory != (row->kind == copy_wire::NodeKind::kDirectory)) {
        return Error(std::errc::state_not_recoverable);
      }
      for (uint64_t offset = 0; offset != src.bytes;) {
        if (CopyCanceled(canceled)) {
          return Error(std::errc::operation_canceled);
        }
        const auto count =
            size_t(std::min<uint64_t>(buffer.size(), src.bytes - offset));
        const auto part = std::span(buffer).first(count);
        // Source IO may acquire the same filesystem guard. Read first, then
        // acquire destination admission for the exact checked native write.
        const auto read = source.Read(index, offset, part, canceled);
        if (read.error || read.bytes != count) {
          return read.error ? read.error : Error(std::errc::io_error);
        }
        if (auto error = Write(record, *row, stage, offset, part, canceled)) {
          return error;
        }
        offset += count;
      }
    }
    return {};
  }

  std::error_code Write(const copy_wire::Record& record,
                        const copy_wire::Member& row, const std::string& stage,
                        uint64_t offset, std::span<const uint8_t> data,
                        const std::atomic<bool>* canceled) const {
    std::error_code error;
    auto guard = Begin(error);
    if (!guard) {
      return error;
    }
    Fd tree(openat(root->state_->directory, stage.c_str(),
                   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct stat info;
    if (tree.value < 0 || fstat(tree.value, &info)) {
      return NativeError();
    }
    if (uint64_t(info.st_ino) != record.tree_inode ||
        uint32_t(info.st_mode) != record.tree_mode ||
        info.st_uid != geteuid()) {
      return Error(std::errc::state_not_recoverable);
    }
    if ((error = ConfinedMount(tree.value, root->state_->mount))) {
      return error;
    }
    const auto relative = xe::to_path(row.relative);
    std::string leaf;
    auto parent = Parent(tree.value, relative, leaf, error);
    if (parent.value < 0 ||
        (error = ConfinedMount(parent.value, root->state_->mount))) {
      return error;
    }
    Fd file(openat(parent.value, leaf.c_str(),
                   O_WRONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (file.value < 0 || fstat(file.value, &info)) {
      return NativeError();
    }
    if (!S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        uint64_t(info.st_ino) != row.inode ||
        uint32_t(info.st_mode) != row.mode || info.st_uid != geteuid() ||
        uint64_t(info.st_size) != offset) {
      return Error(std::errc::state_not_recoverable);
    }
    const auto physical = root->path() / stage / relative;
    if ((error = ConfinedMount(file.value, root->state_->mount))) {
      return error;
    }
    if (guard->Conflicts(physical, false, info.st_dev, info.st_ino)) {
      return Error(std::errc::device_or_resource_busy);
    }
    if ((error = guard->Admit(data.size() + kMetadataAllowance))) {
      return error;
    }
    if (CopyCanceled(canceled)) {
      return Error(std::errc::operation_canceled);
    }
    while (!data.empty()) {
      const auto written =
          pwrite(file.value, data.data(), data.size(), off_t(offset));
      if (written < 0 && errno == EINTR) {
        continue;
      }
      if (written <= 0) {
        return written < 0 ? NativeError() : Error(std::errc::io_error);
      }
      const auto bytes = size_t(written);
      offset += bytes;
      data = data.subspan(bytes);
    }
    return {};
  }

  std::error_code Seal(
      const std::shared_ptr<const HostStorageSnapshotToken>& token,
      const copy_wire::Record& record, const MediaCopySource& source,
      const std::atomic<bool>* canceled, CatalogResult& catalog_result) const {
    std::error_code error;
    auto batch = BeginRow(token, error);
    if (!batch) {
      return error;
    }
    CopyTree staged{copy_wire::StageLeaf(record.id)};
    CopyTree payload{copy_wire::PayloadLeaf(record.id)};
    if ((error = Probe(staged)) || (error = Probe(payload))) {
      return error;
    }
    copy_wire::Record next = record;
    next.phase = copy_wire::Phase::kCommitPending;
    next.members.clear();
    for (const auto& row : staged.rows) {
      next.members.push_back(row.member);
    }
    copy_wire::Observation seen{identity, staged.View(identity.filesystem),
                                payload.View(identity.filesystem)};
    // CanTransition requires durability. Check the same identity criteria
    // structurally before any file sync, then set the real receipt below.
    if (copy_wire::InspectRecovery(next, seen) !=
            copy_wire::RecoveryAction::kPublishStage ||
        copy_wire::InspectRecovery(record, seen) !=
            copy_wire::RecoveryAction::kBeginDiscard ||
        RemovalLeaseConflict(*batch->guard_, root->path() / staged.leaf,
                             staged.native)) {
      return Error(std::errc::state_not_recoverable);
    }
    FlushTreeNode tree;
    size_t remaining = copy_wire::kMaximumMembers + 1;
    const int fd = root->state_->directory;
    error = PrepareFlushTree(fd, staged.leaf, root->state_->device,
                             root->state_->mount, tree, remaining);
    if (!error && !SameCopyTree(staged.native, tree)) {
      error = Error(std::errc::state_not_recoverable);
    }
    if (!error) {
      error = SyncFlushTree(tree, false);
    }
    if (!error) {
      error = SyncFlushTree(tree, true);
    }
    if (!error) {
      error = RevalidateFlushTree(fd, tree, root->state_->mount);
    }
    if (!error && SyncStorage(fd)) {
      error = NativeError();
    }
    if (error) {
      return error;
    }
    seen.stage.durable = true;
    if (!copy_wire::CanTransition(record, next, seen)) {
      return Error(std::errc::state_not_recoverable);
    }
    if (CopyCanceled(canceled)) {
      return Error(std::errc::operation_canceled);
    }
    batch.reset();
    if (auto source_error = source.CheckCurrent()) {
      return source_error;
    }
    return Persist(token, next, catalog_result);
  }

  Result Drive(std::string_view id, Goal goal,
               const copy_wire::Record* expected = nullptr,
               Result result = {}) const {
    using copy_wire::Phase;
    using enum copy_wire::RecoveryAction;
    // The longest true route persists one intent, retires, then clears it.
    for (unsigned step = 0; step != 3; ++step) {
      auto token = ReadRow(id, result.error);
      if (!token) {
        return result;
      }
      auto record = ReadCopy(*token, result.error);
      if (!record) {
        return result;
      }
      if (!step && expected && *record != *expected) {
        result.error = Error(std::errc::state_not_recoverable);
        return result;
      }
      auto batch = BeginRow(token, result.error);
      if (!batch) {
        return result;
      }
      result.catalog.phase = record->phase;
      result.catalog.durable = true;
      result.catalog.erased = false;
      if (goal != Goal::kRecover && record->phase != Phase::kReady &&
          record->phase != Phase::kRemovalPending) {
        result.error = Error(std::errc::operation_in_progress);
        return result;
      }
      if (goal == Goal::kBeginRemoval &&
          record->phase == Phase::kRemovalPending) {
        return result;
      }
      CopyTree staged{copy_wire::StageLeaf(id)};
      CopyTree payload{copy_wire::PayloadLeaf(id)};
      if ((result.error = Probe(staged)) || (result.error = Probe(payload))) {
        return result;
      }
      copy_wire::Observation seen{identity, staged.View(identity.filesystem),
                                  payload.View(identity.filesystem)};
      if (record->phase == Phase::kRemovalPending &&
          HostStorageProtection::MediaCopyGuestExcluded(*root, payload.leaf,
                                                        record->tree_inode)) {
        seen.guest = copy_wire::Rundown::kColdStartNoPublication;
        seen.drained_id = record->id;
        seen.drained_tree_inode = record->tree_inode;
      }
      auto action = copy_wire::InspectRecovery(*record, seen);
      if (record->phase == Phase::kReady && goal != Goal::kRecover) {
        auto next = *record;
        next.phase = Phase::kRemovalPending;
        if (!copy_wire::CanTransition(*record, next, seen)) {
          result.error = Error(std::errc::state_not_recoverable);
          return result;
        }
        batch.reset();
        result.error = Persist(token, next, result.catalog);
        if (result.error || goal == Goal::kBeginRemoval) {
          return result;
        }
        continue;
      }
      if (action == kMountPayload) {
        result.ready = true;
        return result;
      }
      if (action == kRefuse || action == kAwaitRundown) {
        result.error =
            Error(action == kRefuse ? std::errc::state_not_recoverable
                                    : std::errc::device_or_resource_busy);
        return result;
      }
      if (action == kBeginDiscard) {
        auto next = *record;
        next.phase = Phase::kDiscarding;
        if (!copy_wire::CanTransition(*record, next, seen)) {
          result.error = Error(std::errc::state_not_recoverable);
          return result;
        }
        batch.reset();
        if ((result.error = Persist(token, next, result.catalog))) {
          return result;
        }
        continue;
      }
      const int fd = root->state_->directory;
      if (action == kPublishStage) {
        if (RemovalLeaseConflict(*batch->guard_, root->path() / staged.leaf,
                                 staged.native)) {
          result.error = Error(std::errc::device_or_resource_busy);
          return result;
        }
        result.error = batch->guard_->Admit(kMetadataAllowance);
        if (!result.error) {
          result.error = RenameAtNoReplace(fd, staged.leaf.c_str(), fd,
                                           payload.leaf.c_str(), nullptr);
        }
        if (result.error) {
          return result;
        }
        result.payload_published = true;
        if (SyncStorage(fd)) {
          result.error = NativeError();
          return result;
        }
        continue;
      }
      if (action == kConfirmPayload) {
        if (SyncStorage(fd)) {
          result.error = NativeError();
          return result;
        }
        seen.payload.durable = true;
        auto next = *record;
        next.phase = Phase::kReady;
        if (!copy_wire::CanTransition(*record, next, seen)) {
          result.error = Error(std::errc::state_not_recoverable);
          return result;
        }
        batch.reset();
        result.error = Persist(token, next, result.catalog);
        result.ready = !result.error;
        return result;
      }
      if (action == kPurgeStage || action == kPurgePayload) {
        auto& target = action == kPurgeStage ? staged : payload;
        if (RemovalLeaseConflict(*batch->guard_, root->path() / target.leaf,
                                 target.native)) {
          result.error = Error(std::errc::device_or_resource_busy);
          return result;
        }
        if (action == kPurgePayload &&
            flock(target.native.directory.value, LOCK_EX | LOCK_NB)) {
          result.error = errno == EWOULDBLOCK
                             ? Error(std::errc::device_or_resource_busy)
                             : NativeError();
          return result;
        }
        if ((result.error = RemovePrepared(fd, target.native))) {
          return result;
        }
        result.payload_removed = action == kPurgePayload;
        continue;
      }
      if (action == kConfirmRetirement) {
        if (SyncStorage(fd)) {
          result.error = NativeError();
          return result;
        }
        seen.stage.durable = true;
        seen.payload.durable = true;
        action = copy_wire::InspectRecovery(*record, seen);
      }
      if (action != kFinishDiscard && action != kFinishRemoval) {
        result.error = Error(std::errc::state_not_recoverable);
        return result;
      }
      batch.reset();
      const auto deleted = SnapshotPublisher::DeleteInternal(
          *recovery, std::move(token), nullptr,
          PrivateSnapshotPurpose::kMediaReference);
      result.error = deleted.error     ? deleted.error
                     : deleted.durable ? std::error_code{}
                                       : Error(std::errc::io_error);
      if (deleted.published || deleted.durable) {
        result.catalog.phase.reset();
        result.catalog.published |= deleted.published;
        result.catalog.durable = deleted.durable;
        result.catalog.erased = true;
      }
      result.payload_removed |= action == kFinishRemoval && !result.error;
      return result;
    }
    result.error = Error(std::errc::state_not_recoverable);
    return result;
  }
};
#else
struct ManagedMediaCopyOwner::State {};
#endif

ManagedMediaCopyOwner::ManagedMediaCopyOwner(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

ManagedMediaCopyOwner::~ManagedMediaCopyOwner() = default;

std::shared_ptr<const ManagedMediaCopyOwner::Registration>
ManagedMediaCopyOwner::RetainRegistration() const {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  return state_->registration;
#else
  return {};
#endif
}

std::shared_ptr<const ManagedMediaCopyOwner::Registration>
ManagedMediaCopyOwner::RegisterPayload(
    std::shared_ptr<HostStorageRoot> data_parent,
    std::shared_ptr<const MediaReferenceStore::Metadata> catalog,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery,
    std::error_code& error, bool create) {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  if (!data_parent || !catalog || catalog->error() || !catalog->root() ||
      !recovery || recovery->error() ||
      catalog->root()->path() != data_parent->path() / ".xenia-media-v1" ||
      !data_parent->directory_identity() ||
      !catalog->root()->directory_identity() ||
      !data_parent->directory_identity()->SameEntry(
          ".xenia-media-v1", *catalog->root()->directory_identity(), {}) ||
      global_critical_region::is_held_by_current_thread()) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  error = data_parent->EnsureMediaReferenceReserve();
  if (!error) {
    error = recovery->CheckTarget(*catalog->root());
  }
  if (error) {
    return {};
  }
  auto state = std::shared_ptr<Registration>(new Registration());
  state->catalog_ = std::move(catalog);
  state->recovery_ = std::move(recovery);
  std::unique_ptr<HostStorageBootstrapDirectory> bootstrap;
  auto backing = data_parent->Subroot(kCopyStore, false, error);
  if (create && !backing && error == std::errc::no_such_file_or_directory) {
    bootstrap = data_parent->BeginBootstrapDirectory(
        kCopyStore, MediaReferenceStore::NewId(), error);
    if (!bootstrap || error) {
      return {};
    }
    const auto& root = bootstrap->root();
    const auto marker = CopyMarker({MediaReferenceStore::NewId(),
                                    uint64_t(root->state_->device),
                                    uint64_t(root->state_->inode)});
    const auto written = root->PublishBootstrapRecord(
        kCopyOwnerMarker,
        std::span(reinterpret_cast<const uint8_t*>(marker.data()),
                  marker.size()),
        MediaReferenceStore::NewId());
    if (written.error || !written.durable) {
      error = written.error ? written.error : Error(std::errc::io_error);
      return {};
    }
    const auto published = data_parent->PublishBootstrapDirectory(*bootstrap);
    backing = published.canonical_root;
    if (published.error || !published.durable || !backing) {
      error = published.error ? published.error : Error(std::errc::io_error);
      return {};
    }
  }
  if (!backing || error) {
    return {};
  }
  const auto marker = backing->CaptureSnapshot(kCopyOwnerMarker, 128, error);
  if (!marker || !marker->exists()) {
    if (!error) {
      error = Error(std::errc::bad_message);
    }
    return {};
  }
  state->identity_ = {std::string(CopyMarkerNonce(marker->bytes())),
                      uint64_t(backing->state_->device),
                      uint64_t(backing->state_->inode)};
  const auto expected = CopyMarker(state->identity_);
  if (state->identity_.nonce.empty() ||
      !std::ranges::equal(expected, marker->bytes())) {
    error = Error(std::errc::bad_message);
    return {};
  }
  if (!bootstrap) {
    bootstrap = data_parent->ResumeRetainedBootstrapDirectory(kCopyStore,
                                                              *backing, error);
    if (error) {
      return {};
    }
    if (bootstrap) {
      const auto published = data_parent->PublishBootstrapDirectory(*bootstrap);
      backing = published.canonical_root;
      if (published.error || !published.durable || !backing) {
        error = published.error ? published.error : Error(std::errc::io_error);
        return {};
      }
    }
  }
  state->root_ = HostStorageProtection::Protect(
      *backing, error, 5,
      bootstrap ? backing->state_->bootstrap_group : nullptr);
  if (!state->root_) {
    return {};
  }
  bootstrap.reset();
  state->marker_ = state->root_->CaptureSnapshot(kCopyOwnerMarker, 128, error);
  if (!state->marker_ || !state->marker_->exists() ||
      !std::ranges::equal(expected, state->marker_->bytes())) {
    if (!error) {
      error = Error(std::errc::bad_message);
    }
    return {};
  }
  const auto barrier = state->root_->ObserveSnapshotDurability(*state->marker_);
  if (barrier.error || !barrier.durable ||
      (error = data_parent->FlushDirectory())) {
    if (!error) {
      error = barrier.error ? barrier.error : Error(std::errc::io_error);
    }
    return {};
  }
  return state;
#else
  error = Error(std::errc::operation_not_supported);
  return {};
#endif
}

std::unique_ptr<ManagedMediaCopyOwner> ManagedMediaCopyOwner::Open(
    std::shared_ptr<const Registration> registration,
    std::shared_ptr<const MediaReferenceStore::WriterLease> writer,
    std::error_code& error) {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  error.clear();
  if (!registration || !writer || !writer->lease_ ||
      registration->catalog_ != writer->metadata_) {
    error = Error(std::errc::permission_denied);
    return {};
  }
  auto state = std::make_unique<State>(std::move(registration));
  if (writer->copy_operation_.exchange(true, std::memory_order_acq_rel)) {
    error = Error(std::errc::device_or_resource_busy);
    return {};
  }
  state->writer = std::move(writer);
  auto guard = state->Begin(error);
  if (!guard || (error = state->CheckMarker())) {
    return {};
  }
  return std::unique_ptr<ManagedMediaCopyOwner>(
      new ManagedMediaCopyOwner(std::move(state)));
#else
  error = Error(std::errc::operation_not_supported);
  return {};
#endif
}

std::unique_ptr<ManagedMediaCopyOwner> ManagedMediaCopyOwner::Open(
    std::shared_ptr<HostStorageRoot> data_parent,
    std::shared_ptr<const MediaReferenceStore::Metadata> catalog,
    std::shared_ptr<const SnapshotRecoveryOwner> recovery,
    std::error_code& error) {
  auto writer = MediaReferenceStore::AcquireWriter(catalog, error);
  if (!writer) {
    return {};
  }
  auto registration = RegisterPayload(
      std::move(data_parent), std::move(catalog), std::move(recovery), error);
  return registration ? Open(std::move(registration), std::move(writer), error)
                      : nullptr;
}

ManagedMediaCopyOwner::Result ManagedMediaCopyOwner::Import(
    const ImportRequest& request, const MediaCopySource& source,
    const std::atomic<bool>* canceled) {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  Result result;
  if (CopyCanceled(canceled)) {
    result.error = Error(std::errc::operation_canceled);
    return result;
  }
  auto empty = state_->ReadRow(request.id, result.error);
  if (!empty) {
    return result;
  }
  if (empty->exists()) {
    result.error = Error(std::errc::file_exists);
    return result;
  }
  auto record = state_->MakeStage(request, source, result.error);
  if (!record ||
      (result.error = state_->Persist(empty, *record, result.catalog))) {
    return result;
  }
  result.error = state_->Stream(*record, source, canceled);
  if (result.error) {
    return result;
  }
  auto prepared = state_->ReadRow(request.id, result.error);
  if (!prepared) {
    return result;
  }
  auto observed = state_->ReadCopy(*prepared, result.error);
  if (!observed || *observed != *record) {
    if (!result.error) {
      result.error = Error(std::errc::state_not_recoverable);
    }
    return result;
  }
  if ((result.error =
           state_->Seal(prepared, *record, source, canceled, result.catalog))) {
    return result;
  }
  return state_->Drive(request.id, State::Goal::kRecover, nullptr,
                       std::move(result));
#else
  return {.error = Error(std::errc::operation_not_supported)};
#endif
}

ManagedMediaCopyOwner::Result ManagedMediaCopyOwner::Recover(
    std::string_view id) {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  return state_->Drive(id, State::Goal::kRecover);
#else
  return {.error = Error(std::errc::operation_not_supported)};
#endif
}

ManagedMediaCopyOwner::Result ManagedMediaCopyOwner::Recover(
    const managed_media_copy::Record& expected) {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  return state_->Drive(expected.id, State::Goal::kRecover, &expected);
#else
  return {.error = Error(std::errc::operation_not_supported)};
#endif
}

ManagedMediaCopyOwner::Result ManagedMediaCopyOwner::BeginRemoval(
    const managed_media_copy::Record& expected) {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  return state_->Drive(expected.id, State::Goal::kBeginRemoval, &expected);
#else
  return {.error = Error(std::errc::operation_not_supported)};
#endif
}

ManagedMediaCopyOwner::Result ManagedMediaCopyOwner::Remove(
    std::string_view id) {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  return state_->Drive(id, State::Goal::kRemove);
#else
  return {.error = Error(std::errc::operation_not_supported)};
#endif
}

std::shared_ptr<HostStorageRoot> ManagedMediaCopyOwner::CaptureReadyPayload(
    const managed_media_copy::Record& expected, std::error_code& error) const {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  const auto& id = expected.id;
  auto token = state_->ReadRow(id, error);
  if (!token) {
    return {};
  }
  auto record = state_->ReadCopy(*token, error);
  if (!record) {
    return {};
  }
  if (*record != expected) {
    error = Error(std::errc::state_not_recoverable);
    return {};
  }
  auto batch = state_->BeginRow(token, error);
  if (!batch) {
    return {};
  }
  CopyTree staged{copy_wire::StageLeaf(id)};
  CopyTree payload{copy_wire::PayloadLeaf(id)};
  if ((error = state_->Probe(staged)) || (error = state_->Probe(payload))) {
    return {};
  }
  const copy_wire::Observation observed{
      state_->identity, staged.View(state_->identity.filesystem),
      payload.View(state_->identity.filesystem)};
  if (copy_wire::InspectRecovery(*record, observed) !=
      copy_wire::RecoveryAction::kMountPayload) {
    error = Error(std::errc::no_such_device);
    return {};
  }
  auto child = std::make_unique<HostStorageRoot::State>();
  child->path = state_->root->path() / payload.leaf;
  child->read_only = true;
  child->format_eligible = false;
  child->space = state_->root->state_->space;
  child->dependency = state_->root;
  child->device = payload.native.identity.st_dev;
  child->inode = payload.native.identity.st_ino;
  child->mount = state_->root->state_->mount;
  child->directory = fcntl(payload.native.directory.value, F_DUPFD_CLOEXEC, 0);
  if (child->directory < 0 || flock(child->directory, LOCK_SH | LOCK_NB)) {
    error = errno == EWOULDBLOCK ? Error(std::errc::device_or_resource_busy)
                                 : NativeError();
    return {};
  }
  child->directory_identity =
      HostStorageDirectoryIdentity::Capture(child->path, error);
  if (!child->directory_identity ||
      !child->directory_identity->MatchesNativeDirectory(child->device,
                                                         child->inode)) {
    if (!error) {
      error = Error(std::errc::no_such_device);
    }
    return {};
  }
  auto captured =
      std::shared_ptr<HostStorageRoot>(new HostStorageRoot(std::move(child)));
  error = captured->Validate();
  return error ? nullptr : std::move(captured);
#else
  error = Error(std::errc::operation_not_supported);
  return {};
#endif
}

std::shared_ptr<MediaSelection> ManagedMediaCopyOwner::OpenReadySelection(
    const managed_media_copy::Record& expected, std::error_code& error) const {
#if XE_PLATFORM_LINUX || XE_PLATFORM_MAC
  const auto ready = CaptureReadyPayload(expected, error);
  if (!ready) {
    return {};
  }
  auto projected = state_->root->CaptureManagedMediaGuestRoot(ready, error);
  return projected ? MediaSelection::CaptureFolder(projected, error) : nullptr;
#else
  error = Error(std::errc::operation_not_supported);
  return {};
#endif
}
