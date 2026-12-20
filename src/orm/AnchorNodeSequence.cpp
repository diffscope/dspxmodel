#include "AnchorNodeSequence.h"
#include "AnchorNodeSequence_p.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

#include <dini/engine.h>

#include <dspxmodelCore/Schema.h>
#include <dspxmodelORM/AnchorNode.h>
#include <dspxmodelORM/Model.h>
#include <dspxmodelORM/Parameter.h>
#include <dspxmodelORM/private/Model_p.h>
#include <dspxmodelORM/private/ORMBinding_p.h>
#include <dspxmodelORM/private/ORMUtils_p.h>

namespace dspx {

    namespace {

        QList<AnchorNode *> anchorNodesFromView(ModelPrivate *model, const dini::View &view) {
            QList<AnchorNode *> result;
            for (const auto &snapshot : view.toVector()) {
                if (auto *item = model->ensure<AnchorNode>(snapshot)) {
                    result.append(item);
                }
            }
            return result;
        }

        AnchorNode *queryAnchorNode(ModelPrivate *model,
                                    Handle relationHandle,
                                    dini::ComparisonOperator comparison,
                                    std::int64_t x,
                                    dini::SortDirection direction) {
            auto filter = dini::FilterExpression::all({
                orm::parentFilter(Schema::anchorNodeParent(), relationHandle),
                dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::anchorNodeXColumn()),
                                                    comparison,
                                                    dini::Value(x))),
            });
            const auto view = model->engine->query(Schema::anchorNodeTable(), {
                .filter = std::move(filter),
                .sortKeys = orm::sortKeys(orm::anchorNodeOrderSpec(), direction),
            });
            if (auto snapshot = orm::firstSnapshot(view)) {
                return model->ensure<AnchorNode>(*snapshot);
            }
            return nullptr;
        }

    }

    AnchorNodeSequencePrivate::AnchorNodeSequencePrivate(AnchorNodeSequence *q, Parameter *parameter, AnchorNodeSequence::AnchorNodeRole role)
        : q_ptr(q), parameter(parameter), role(role), jsIterable(new JSIterable(q, JSIterable::Sequence)) {
    }

    Handle AnchorNodeSequencePrivate::relationHandle() const {
        auto *modelData = ModelPrivate::get(parameter->model());
        return orm::resolveRoleRelation(*modelData,
                                        cachedRelationHandle,
                                        cachedRelationEpoch,
                                        Schema::parameterAnchorNodeRelationTable(),
                                        Schema::parameterAnchorNodeRelationParent(),
                                        parameter->handle(),
                                        Schema::parameterAnchorNodeRelationRoleColumn(),
                                        static_cast<std::int64_t>(role));
    }

    dini::Value AnchorNodeSequencePrivate::associationValue() const {
        return orm::valueFromHandle(relationHandle());
    }

    void AnchorNodeSequencePrivate::refresh(bool notify) {
        Q_Q(AnchorNodeSequence);
        auto *modelData = ModelPrivate::get(parameter->model());
        const auto group = modelData->engine->orderedGroup(Schema::anchorNodeOrderIndex(),
                                                          std::array {associationValue()});
        const auto newSize = static_cast<int>(group.count);
        auto *newFirst = modelData->ensure<AnchorNode>(orm::handleFromId(group.first));
        auto *newLast = modelData->ensure<AnchorNode>(orm::handleFromId(group.last));

        const bool sizeChanged = size != newSize;
        const bool firstChanged = first != newFirst;
        const bool lastChanged = last != newLast;
        size = newSize;
        first = newFirst;
        last = newLast;

        if (!notify) {
            return;
        }
        if (sizeChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->sizeChanged(sequence->size()); });
        }
        if (firstChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->firstItemChanged(sequence->firstItem()); });
        }
        if (lastChanged) {
            orm::ColumnNotificationScope::notify(q, [](auto *sequence) { emit sequence->lastItemChanged(sequence->lastItem()); });
        }
    }

    AnchorNodeSequence::AnchorNodeSequence(Parameter *parameter, AnchorNodeRole role)
        : QObject(parameter), d_ptr(new AnchorNodeSequencePrivate(this, parameter, role)) {
    }

    AnchorNodeSequence::~AnchorNodeSequence() = default;

    int AnchorNodeSequence::size() const {
        Q_D(const AnchorNodeSequence);
        return d->size;
    }

    AnchorNode *AnchorNodeSequence::firstItem() const {
        Q_D(const AnchorNodeSequence);
        return d->first;
    }

    AnchorNode *AnchorNodeSequence::lastItem() const {
        Q_D(const AnchorNodeSequence);
        return d->last;
    }

    QList<AnchorNode *> AnchorNodeSequence::slice(int position, int length) const {
        if (position < 0 || length <= 0) {
            return {};
        }
        const auto queryEnd = static_cast<std::int64_t>(position) + static_cast<std::int64_t>(length);
        Q_D(const AnchorNodeSequence);
        const auto relation = d->relationHandle();
        if (!relation) {
            return {};
        }
        auto *modelData = ModelPrivate::get(parameter()->model());
        auto filter = dini::FilterExpression::all({
            orm::parentFilter(Schema::anchorNodeParent(), relation),
            dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::anchorNodeXColumn()),
                                                dini::ComparisonOperator::GreaterOrEqual,
                                                dini::Value(static_cast<std::int64_t>(position)))),
            dini::FilterExpression(dini::Filter(dini::FieldRef::column(Schema::anchorNodeXColumn()),
                                                dini::ComparisonOperator::Less,
                                                dini::Value(queryEnd))),
        });
        const auto view = modelData->engine->query(Schema::anchorNodeTable(), {
            .filter = std::move(filter),
            .sortKeys = orm::sortKeys(orm::anchorNodeOrderSpec()),
        });
        return anchorNodesFromView(modelData, view);
    }

    QList<AnchorNode *> AnchorNodeSequence::sliceEffective(int position, int length) const {
        if (position < 0 || length <= 0) {
            return {};
        }
        const auto queryStart = static_cast<std::int64_t>(position);
        const auto queryEnd = queryStart + static_cast<std::int64_t>(length);
        Q_D(const AnchorNodeSequence);
        const auto relation = d->relationHandle();
        if (!relation) {
            return {};
        }
        auto *modelData = ModelPrivate::get(parameter()->model());
        auto result = slice(position, length);

        auto *left = queryAnchorNode(modelData,
                                     relation,
                                     dini::ComparisonOperator::LessOrEqual,
                                     queryStart,
                                     dini::SortDirection::Descending);
        if (left && (result.isEmpty() || result.first() != left)) {
            result.prepend(left);
        }

        auto *right = queryAnchorNode(modelData,
                                      relation,
                                      dini::ComparisonOperator::GreaterOrEqual,
                                      queryEnd,
                                      dini::SortDirection::Ascending);
        if (right) {
            result.append(right);
        }

        if (result.size() < 2) {
            return result;
        }

        auto *firstSegmentLeft = result.first();
        auto *lastSegmentLeft = result.at(result.size() - 2);
        auto *lastSegmentRight = result.last();
        if (firstSegmentLeft->interpolationMode() == AnchorNode::Hermite) {
            if (auto *reference = queryAnchorNode(modelData,
                                                  relation,
                                                  dini::ComparisonOperator::Less,
                                                  static_cast<std::int64_t>(firstSegmentLeft->x()),
                                                  dini::SortDirection::Descending)) {
                result.prepend(reference);
            }
        }
        if (lastSegmentLeft->interpolationMode() == AnchorNode::Hermite) {
            if (auto *reference = queryAnchorNode(modelData,
                                                  relation,
                                                  dini::ComparisonOperator::Greater,
                                                  static_cast<std::int64_t>(lastSegmentRight->x()),
                                                  dini::SortDirection::Ascending)) {
                result.append(reference);
            }
        }
        return result;
    }

    bool AnchorNodeSequence::contains(AnchorNode *item) const {
        return item && item->anchorNodeSequence() == this;
    }

    bool AnchorNodeSequence::insertItem(AnchorNode *item) {
        auto *modelData = ModelPrivate::get(parameter()->model());
        if (modelData->recordingTransaction()) {
            const auto association = AnchorNodeSequencePrivate::get(this)->associationValue();
            if (!association.isNull() && modelData->recordAssociation(item, Schema::anchorNodeParent().column(),
                                                                       dini::Value::null(), association)) return true;
        }
        if (ModelPrivate::get(parameter()->model())->deferMutation(this, &AnchorNodeSequence::insertItem, item)) {
            return true;
        }
        if (!item || item->model() != parameter()->model() || item->anchorNodeSequence()) {
            return false;
        }
        Q_D(const AnchorNodeSequence);
        const auto associationValue = d->associationValue();
        if (associationValue.isNull()) {
            return false;
        }
        ModelPrivate::get(parameter()->model())->update(item->handle(), {
            dini::ColumnValue {.column = Schema::anchorNodeParent().column(), .value = associationValue},
        });
        return true;
    }

    bool AnchorNodeSequence::removeItem(AnchorNode *item) {
        auto *modelData = ModelPrivate::get(parameter()->model());
        if (modelData->recordingTransaction()) {
            const auto association = AnchorNodeSequencePrivate::get(this)->associationValue();
            if (!association.isNull() && modelData->recordAssociation(item, Schema::anchorNodeParent().column(),
                                                                       association, dini::Value::null())) return true;
        }
        if (ModelPrivate::get(parameter()->model())->deferMutation(this, &AnchorNodeSequence::removeItem, item)) {
            return true;
        }
        if (!contains(item)) {
            return false;
        }
        ModelPrivate::get(parameter()->model())->update(item->handle(), {
            dini::ColumnValue {.column = Schema::anchorNodeParent().column(), .value = dini::Value::null()},
        });
        return true;
    }

    bool AnchorNodeSequence::moveItem(AnchorNode *item, AnchorNodeSequence *sequence) {
        auto *modelData = ModelPrivate::get(parameter()->model());
        if (modelData->recordingTransaction() && sequence && sequence != this &&
            sequence->parameter()->model() == parameter()->model()) {
            const auto oldAssociation = AnchorNodeSequencePrivate::get(this)->associationValue();
            const auto newAssociation = AnchorNodeSequencePrivate::get(sequence)->associationValue();
            if (!oldAssociation.isNull() && !newAssociation.isNull() &&
                modelData->recordAssociation(item, Schema::anchorNodeParent().column(), oldAssociation, newAssociation)) return true;
        }
        if (ModelPrivate::get(parameter()->model())->deferMutation(this, &AnchorNodeSequence::moveItem, item, sequence)) {
            return true;
        }
        if (!contains(item) || !sequence || sequence->parameter()->model() != parameter()->model() || sequence->contains(item)) {
            return false;
        }
        const auto associationValue = AnchorNodeSequencePrivate::get(sequence)->associationValue();
        if (associationValue.isNull()) {
            return false;
        }
        ModelPrivate::get(parameter()->model())->update(item->handle(), {
            dini::ColumnValue {.column = Schema::anchorNodeParent().column(), .value = associationValue},
        });
        return true;
    }

    AnchorNodeSequence::AnchorNodeRole AnchorNodeSequence::role() const {
        Q_D(const AnchorNodeSequence);
        return d->role;
    }

    Parameter *AnchorNodeSequence::parameter() const {
        Q_D(const AnchorNodeSequence);
        return d->parameter;
    }

}

#include "moc_AnchorNodeSequence.cpp"
